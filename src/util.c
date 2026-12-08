/* util.c - settings, supported formats, image load/save, message dialogs */
#include "common.h"
#include <errno.h>
#include <string.h>
#include <unistd.h>
#include <glib/gstdio.h>

Settings settings;
static GHashTable *exts;

static char *settings_file(void)
{
    return g_build_filename(g_get_user_config_dir(), APP_ID, "settings.ini", NULL);
}

static int key_int(GKeyFile *k, const char *key, int def, int lo, int hi)
{
    GError *e = NULL;
    int v = g_key_file_get_integer(k, "main", key, &e);
    if (e) {
        g_error_free(e);
        return def;
    }
    return CLAMP(v, lo, hi);
}

static double key_double(GKeyFile *k, const char *key, double def, double lo, double hi)
{
    GError *e = NULL;
    double v = g_key_file_get_double(k, "main", key, &e);
    if (e) {
        g_error_free(e);
        return def;
    }
    return CLAMP(v, lo, hi);
}

void settings_load(void)
{
    settings.last_dir = NULL;
    settings.thumb_size = 160;
    settings.slide_interval = 3;
    settings.jpeg_quality = 90;
    settings.batch_keep_quality = TRUE;
    settings.preload = 3;
    settings.cache_mb = 1024;
    save_opts_defaults(&settings.save);
    settings.msr_mode = 0;
    settings.msr_preset = 7;   /* 1/1.8" */
    settings.msr_unit = 1;     /* mm */
    settings.msr_sensor_w = 7.18;
    settings.msr_sensor_h = 5.32;
    settings.msr_pitch = 3.45;
    settings.msr_mag = 1.0;

    GKeyFile *k = g_key_file_new();
    char *f = settings_file();
    if (g_key_file_load_from_file(k, f, G_KEY_FILE_NONE, NULL)) {
        settings.last_dir = g_key_file_get_string(k, "main", "last_dir", NULL);
        settings.thumb_size = key_int(k, "thumb_size", 160, 64, 400);
        settings.slide_interval = key_int(k, "slide_interval", 3, 1, 60);
        settings.jpeg_quality = key_int(k, "jpeg_quality", 90, 1, 100);
        settings.batch_keep_quality = key_int(k, "batch_keep_jpeg_quality", 1, 0, 1);
        settings.preload = key_int(k, "preload", 3, 0, 10);
        settings.cache_mb = key_int(k, "cache_mb", 1024, 128, 16384);
        SaveOpts *o = &settings.save;
        o->subsampling = key_int(k, "jpeg_subsampling", o->subsampling, 0, 2);
        o->progressive = key_int(k, "jpeg_progressive", o->progressive, 0, 1);
        o->png_level = key_int(k, "png_level", o->png_level, 0, 9);
        o->tiff_comp = key_int(k, "tiff_compression", o->tiff_comp, 0, 4);
        o->webp_quality = key_int(k, "webp_quality", o->webp_quality, 1, 100);
        o->webp_preset = key_int(k, "webp_preset", o->webp_preset, 0, 5);
        settings.msr_mode = key_int(k, "measure_mode", 0, 0, 2);
        settings.msr_preset = key_int(k, "measure_sensor", 7, 0, 99);
        settings.msr_unit = key_int(k, "measure_unit", 1, 0, 4);
        settings.msr_sensor_w = key_double(k, "measure_sensor_w", 7.18, 0.5, 100);
        settings.msr_sensor_h = key_double(k, "measure_sensor_h", 5.32, 0.5, 100);
        settings.msr_pitch = key_double(k, "measure_pitch", 3.45, 0.1, 100);
        settings.msr_mag = key_double(k, "measure_magnification", 1.0, 0.0001, 1000);
    }
    g_free(f);
    g_key_file_free(k);
}

void settings_save(void)
{
    GKeyFile *k = g_key_file_new();
    char *f = settings_file();
    char *d = g_path_get_dirname(f);
    g_mkdir_with_parents(d, 0700);
    if (settings.last_dir)
        g_key_file_set_string(k, "main", "last_dir", settings.last_dir);
    g_key_file_set_integer(k, "main", "thumb_size", settings.thumb_size);
    g_key_file_set_integer(k, "main", "slide_interval", settings.slide_interval);
    g_key_file_set_integer(k, "main", "jpeg_quality", settings.jpeg_quality);
    g_key_file_set_integer(k, "main", "batch_keep_jpeg_quality", settings.batch_keep_quality);
    g_key_file_set_integer(k, "main", "preload", settings.preload);
    g_key_file_set_integer(k, "main", "cache_mb", settings.cache_mb);
    const SaveOpts *o = &settings.save;
    g_key_file_set_integer(k, "main", "jpeg_subsampling", o->subsampling);
    g_key_file_set_integer(k, "main", "jpeg_progressive", o->progressive);
    g_key_file_set_integer(k, "main", "png_level", o->png_level);
    g_key_file_set_integer(k, "main", "tiff_compression", o->tiff_comp);
    g_key_file_set_integer(k, "main", "webp_quality", o->webp_quality);
    g_key_file_set_integer(k, "main", "webp_preset", o->webp_preset);
    g_key_file_set_integer(k, "main", "measure_mode", settings.msr_mode);
    g_key_file_set_integer(k, "main", "measure_sensor", settings.msr_preset);
    g_key_file_set_integer(k, "main", "measure_unit", settings.msr_unit);
    g_key_file_set_double(k, "main", "measure_sensor_w", settings.msr_sensor_w);
    g_key_file_set_double(k, "main", "measure_sensor_h", settings.msr_sensor_h);
    g_key_file_set_double(k, "main", "measure_pitch", settings.msr_pitch);
    g_key_file_set_double(k, "main", "measure_magnification", settings.msr_mag);
    g_key_file_save_to_file(k, f, NULL);
    g_free(d);
    g_free(f);
    g_key_file_free(k);
}

/* Builds the set of file extensions gdk-pixbuf can read. */
void formats_init(void)
{
    exts = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    GSList *fl = gdk_pixbuf_get_formats();
    for (GSList *l = fl; l; l = l->next) {
        gchar **e = gdk_pixbuf_format_get_extensions(l->data);
        for (int i = 0; e[i]; i++)
            g_hash_table_add(exts, g_ascii_strdown(e[i], -1));
        g_strfreev(e);
    }
    g_slist_free(fl);
}

gboolean is_image_file(const char *name)
{
    const char *dot = strrchr(name, '.');
    if (!dot)
        return FALSE;
    char *e = g_ascii_strdown(dot + 1, -1);
    gboolean r = g_hash_table_contains(exts, e);
    g_free(e);
    return r;
}

/* Videos are listed and renamed with the images; they play in the system's video player. */
gboolean is_video_file(const char *name)
{
    static const char *exts[] = {"mp4", "m4v", "mov", "3gp", "3g2", "avi", "mkv", "webm", "mts", "m2ts", "mpg",
                                 "mpeg", "wmv", "flv", "ogv", "vob", "mxf", "insv", "dv", NULL};
    const char *dot = strrchr(name, '.');
    if (!dot || strchr(dot, '/'))
        return FALSE;
    for (int i = 0; exts[i]; i++)
        if (!g_ascii_strcasecmp(dot + 1, exts[i]))
            return TRUE;
    return FALSE;
}

void play_external(GtkWindow *parent, const char *path)
{
    char *uri = g_filename_to_uri(path, NULL, NULL);
    GError *e = NULL;
    if (!uri || !gtk_show_uri_on_window(parent, uri, GDK_CURRENT_TIME, &e))
        msg(parent, GTK_MESSAGE_ERROR, "Could not start a video player:\n%s", e ? e->message : path);
    g_clear_error(&e);
    g_free(uri);
}

/* A still of the video, at most size pixels: from the shared freedesktop thumbnail cache
 * (filled by Dolphin and other file managers) when it is current, else made with
 * ffmpegthumbnailer if installed. NULL when neither works. Safe in worker threads. */
GdkPixbuf *video_thumbnail(const char *path, int size)
{
    static const struct { const char *dir; int px; } cache[] = {
        {"normal", 128}, {"large", 256}, {"x-large", 512}, {"xx-large", 1024},
    };
    GStatBuf st;
    if (g_stat(path, &st) != 0)
        return NULL;
    char *uri = g_filename_to_uri(path, NULL, NULL);
    char *md5 = uri ? g_compute_checksum_for_string(G_CHECKSUM_MD5, uri, -1) : NULL;
    GdkPixbuf *pb = NULL;
    for (gsize i = 0; md5 && !pb && i < G_N_ELEMENTS(cache); i++) {
        if (cache[i].px < MIN(size, 1024))
            continue;
        char *name = g_strconcat(md5, ".png", NULL);
        char *f = g_build_filename(g_get_user_cache_dir(), "thumbnails", cache[i].dir, name, NULL);
        GdkPixbuf *t = gdk_pixbuf_new_from_file(f, NULL);
        const char *mt = t ? gdk_pixbuf_get_option(t, "tEXt::Thumb::MTime") : NULL;
        if (t && mt && g_ascii_strtoll(mt, NULL, 10) == (gint64)st.st_mtime)
            pb = g_object_ref(t);
        g_clear_object(&t);
        g_free(f);
        g_free(name);
    }
    g_free(md5);
    g_free(uri);

    static gsize checked;
    static char *tool;
    if (g_once_init_enter(&checked)) {
        tool = g_find_program_in_path("ffmpegthumbnailer");
        g_once_init_leave(&checked, 1);
    }
    if (!pb && tool) {
        char *out = NULL;
        int fd = g_file_open_tmp("andview-video-XXXXXX.png", &out, NULL);
        if (fd >= 0) {
            close(fd);
            char sz[16];
            g_snprintf(sz, sizeof sz, "%d", size);
            char *argv[] = {tool, "-i", (char *)path, "-o", out, "-s", sz, "-q", "8", "-c", "png", NULL};
            int status = 0;
            if (g_spawn_sync(NULL, argv, NULL, G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL,
                             NULL, NULL, &status, NULL) && g_spawn_check_wait_status(status, NULL))
                pb = gdk_pixbuf_new_from_file(out, NULL);
            g_unlink(out);
            g_free(out);
        }
    }
    if (pb && (gdk_pixbuf_get_width(pb) > size || gdk_pixbuf_get_height(pb) > size)) {
        double k = MIN((double)size / gdk_pixbuf_get_width(pb), (double)size / gdk_pixbuf_get_height(pb));
        GdkPixbuf *r = gdk_pixbuf_scale_simple(pb, MAX(1, (int)(gdk_pixbuf_get_width(pb) * k)),
                                              MAX(1, (int)(gdk_pixbuf_get_height(pb) * k)), GDK_INTERP_BILINEAR);
        g_object_unref(pb);
        pb = r;
    }
    return pb;
}

/* Draws the round "play" sign of radius r centered at (cx, cy). */
void draw_play_sign(cairo_t *cr, double cx, double cy, double r)
{
    cairo_new_path(cr);
    cairo_arc(cr, cx, cy, r, 0, 2 * G_PI);
    cairo_set_source_rgba(cr, 0, 0, 0, 0.55);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.9);
    cairo_set_line_width(cr, MAX(1.5, r / 12));
    cairo_stroke(cr);
    cairo_move_to(cr, cx - r * 0.32, cy - r * 0.48);
    cairo_line_to(cr, cx + r * 0.52, cy);
    cairo_line_to(cr, cx - r * 0.32, cy + r * 0.48);
    cairo_close_path(cr);
    cairo_fill(cr);
}

/* A copy of pb with the play sign in the middle, to tell videos apart in the grid. */
GdkPixbuf *add_play_badge(GdkPixbuf *pb)
{
    int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb);
    cairo_surface_t *s = pixbuf_to_surface(pb);
    cairo_surface_t *o = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    cairo_t *cr = cairo_create(o);
    cairo_set_source_surface(cr, s, 0, 0);
    cairo_paint(cr);
    draw_play_sign(cr, w / 2.0, h / 2.0, MAX(8, MIN(w, h) / 6.0));
    cairo_destroy(cr);
    GdkPixbuf *r = gdk_pixbuf_get_from_surface(o, 0, 0, w, h);
    cairo_surface_destroy(o);
    cairo_surface_destroy(s);
    return r;
}

gboolean format_writable(const char *type)
{
    gboolean r = FALSE;
    GSList *fl = gdk_pixbuf_get_formats();
    for (GSList *l = fl; l; l = l->next) {
        char *n = gdk_pixbuf_format_get_name(l->data);
        if (!strcmp(n, type) && gdk_pixbuf_format_is_writable(l->data))
            r = TRUE;
        g_free(n);
    }
    g_slist_free(fl);
    return r;
}

/* Loads an image as the viewer shows it: oriented, and in sRGB when the file carries another
 * color profile. 16-bit and float TIFF/PNG files with a profile are converted from their
 * full-precision values (8 bits are too coarse for linear data, the shadows would band). */
GdkPixbuf *load_image(const char *path, GError **err)
{
    GdkPixbuf *pb = NULL;
    HiDepth hd;
    if (hidepth_load(path, &hd)) {
        if (hd.icc && !icc_is_srgb(hd.icc, hd.icc_len))
            pb = icc_to_srgb16(hd.icc, hd.icc_len, hd.v16, hd.w, hd.h);
        if (pb && hd.orientation > 1) {
            char o[4];
            g_snprintf(o, sizeof o, "%d", hd.orientation);
            gdk_pixbuf_set_option(pb, "orientation", o);
        }
        hidepth_clear(&hd);
    }
    if (!pb) {
        pb = gdk_pixbuf_new_from_file(path, err);
        if (!pb)
            return NULL;
        color_manage(pb, path);
    }
    GdkPixbuf *r = gdk_pixbuf_apply_embedded_orientation(pb);
    g_object_unref(pb);
    return r;
}

/* Converts in plain C (no GDK calls) so it can run in worker threads. */
cairo_surface_t *pixbuf_to_surface(GdkPixbuf *pb)
{
    int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb);
    int rs = gdk_pixbuf_get_rowstride(pb), nc = gdk_pixbuf_get_n_channels(pb);
    gboolean alpha = gdk_pixbuf_get_has_alpha(pb);
    const guchar *src = gdk_pixbuf_read_pixels(pb);
    cairo_surface_t *s = cairo_image_surface_create(alpha ? CAIRO_FORMAT_ARGB32 : CAIRO_FORMAT_RGB24, w, h);
    if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS)
        return s;
    cairo_surface_flush(s);
    guchar *dst = cairo_image_surface_get_data(s);
    int ds = cairo_image_surface_get_stride(s);
    for (int y = 0; y < h; y++) {
        const guchar *p = src + (gsize)y * rs;
        guint32 *d = (guint32 *)(dst + (gsize)y * ds);
        for (int x = 0; x < w; x++, p += nc) {
            if (alpha) {
                guint a = p[3];
                d[x] = a << 24 | ((p[0] * a + 127) / 255) << 16 | ((p[1] * a + 127) / 255) << 8 |
                       ((p[2] * a + 127) / 255);
            } else {
                d[x] = 0xff000000u | (guint32)p[0] << 16 | (guint32)p[1] << 8 | p[2];
            }
        }
    }
    cairo_surface_mark_dirty(s);
    return s;
}

void msg(GtkWindow *parent, GtkMessageType type, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    char *s = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    GtkWidget *d = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                          type, GTK_BUTTONS_CLOSE, "%s", s);
    gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
    g_free(s);
}

gboolean confirm(GtkWindow *parent, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    char *s = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    GtkWidget *d = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                          GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE, "%s", s);
    gtk_dialog_add_buttons(GTK_DIALOG(d), "_Cancel", GTK_RESPONSE_CANCEL, "_OK", GTK_RESPONSE_OK, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
    gboolean ok = gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK;
    gtk_widget_destroy(d);
    g_free(s);
    return ok;
}

typedef struct { GMainLoop *loop; int resp; gboolean destroyed; } RunInfo;

static void run_response(GtkDialog *d, int resp, RunInfo *ri)
{
    ri->resp = resp;
    if (g_main_loop_is_running(ri->loop))
        g_main_loop_quit(ri->loop);
}

static gboolean run_delete(GtkWidget *w, GdkEvent *e, RunInfo *ri)
{
    run_response(GTK_DIALOG(w), GTK_RESPONSE_DELETE_EVENT, ri);
    return TRUE;
}

static void run_destroy(GtkWidget *w, RunInfo *ri)
{
    ri->destroyed = TRUE;
    run_response(GTK_DIALOG(w), GTK_RESPONSE_NONE, ri);
}

/* Window managers such as KWin dim the parent of a modal dialog, which hides the very
 * effect being previewed. The dialog stays non-modal instead, sits in the bottom-right
 * corner of the parent, and the parent's content is made insensitive while it runs.
 * The image underneath stays exactly where it is. */
int dialog_run(GtkDialog *d)
{
    GtkWindow *parent = gtk_window_get_transient_for(GTK_WINDOW(d));
    GtkWidget *content = parent ? gtk_bin_get_child(GTK_BIN(parent)) : NULL;
    gboolean block = content && gtk_widget_get_sensitive(content);
    RunInfo ri = {g_main_loop_new(NULL, FALSE), GTK_RESPONSE_NONE, FALSE};

    g_object_ref(d);
    gtk_window_set_modal(GTK_WINDOW(d), FALSE);
    gulong h1 = g_signal_connect(d, "response", G_CALLBACK(run_response), &ri);
    gulong h2 = g_signal_connect(d, "delete-event", G_CALLBACK(run_delete), &ri);
    gulong h3 = g_signal_connect(d, "destroy", G_CALLBACK(run_destroy), &ri);
    if (block)
        gtk_widget_set_sensitive(content, FALSE);
    gtk_widget_show(GTK_WIDGET(d));
    if (parent && gtk_widget_get_visible(GTK_WIDGET(parent))) {
        int px, py, pw, ph, dw, dh;
        gtk_window_get_position(parent, &px, &py);
        gtk_window_get_size(parent, &pw, &ph);
        gtk_window_get_size(GTK_WINDOW(d), &dw, &dh);
        gtk_window_move(GTK_WINDOW(d), MAX(px, px + pw - dw - 24), MAX(py, py + ph - dh - 48));
    }
    gtk_window_present(GTK_WINDOW(d));
    g_main_loop_run(ri.loop);

    if (!ri.destroyed) {
        g_signal_handler_disconnect(d, h1);
        g_signal_handler_disconnect(d, h2);
        g_signal_handler_disconnect(d, h3);
    }
    if (block)
        gtk_widget_set_sensitive(content, TRUE);
    g_main_loop_unref(ri.loop);
    g_object_unref(d);
    return ri.resp;
}

/* Moves path to the trash. Where the filesystem has no trash (USB sticks, network
 * shares, /tmp) the user is asked, once per batch through *allow_delete (-1 = not asked
 * yet, 0 = no, 1 = yes), whether to delete permanently instead. Returns FALSE with err
 * unset when the user declined. */
gboolean trash_file(GtkWindow *parent, const char *path, int *allow_delete, GError **err)
{
    GFile *f = g_file_new_for_path(path);
    GError *e = NULL;
    gboolean ok = g_file_trash(f, NULL, &e);
    if (!ok && g_error_matches(e, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED)) {
        g_clear_error(&e);
        if (*allow_delete < 0)
            *allow_delete = confirm(parent, "This location has no trash.\n\nDelete permanently? This cannot be undone.");
        if (*allow_delete == 1)
            ok = g_file_delete(f, NULL, &e);
    }
    if (e)
        g_propagate_error(err, e);
    g_object_unref(f);
    return ok;
}

/* Help > About, in the browser and in the viewer. */
void about_dialog(GtkWindow *parent)
{
    GdkPixbuf *logo = gdk_pixbuf_new_from_resource_at_scale(APP_ICON_RESOURCE, 128, 128, TRUE, NULL);
    gtk_show_about_dialog(parent, "program-name", APP_NAME, "version", APP_VERSION,
                          "comments", "Fast image browser, viewer and editor for Linux.", "logo", logo,
                          "copyright", "© 2026 Andrea Ancillao",
                          "website", "https://github.com/Andrea14-ing/AndView",
                          "website-label", "github.com/Andrea14-ing/AndView",
                          "license-type", GTK_LICENSE_GPL_3_0, NULL);
    if (logo)
        g_object_unref(logo);
}
