/* viewer.c - image viewer window: preloading cache, zoom/pan, fullscreen, slideshow and editing */
#include "common.h"
#include <math.h>
#include <string.h>
#include <unistd.h>
#include <glib/gstdio.h>

#define MAX_UNDO 20

typedef struct Viewer Viewer;
typedef void (*VFn)(Viewer *v);
typedef struct { const char *label; guint key; GdkModifierType mods; VFn fn; } VItem;
typedef struct { const char *title; const VItem *items; } VMenu;

/* ---------- image cache with background preloading ----------
 * Shared with worker threads through a reference count, so jobs that finish
 * after the viewer has closed can still drop their results safely. */

typedef struct {
    GdkPixbuf *pb;
    cairo_surface_t *surf;
    gsize bytes;
} Entry;

typedef struct {
    gint ref;
    gint dead;
    GHashTable *map;       /* path -> Entry */
    GQueue *lru;           /* paths, most recently used first */
    GHashTable *pending;   /* paths being decoded */
    GThreadPool *pool;
    gsize bytes;
} Cache;

typedef struct {
    Cache *c;
    char *path;
    GdkPixbuf *pb;
    cairo_surface_t *surf;
} Job;

static void entry_free(gpointer p)
{
    Entry *e = p;
    g_object_unref(e->pb);
    cairo_surface_destroy(e->surf);
    g_free(e);
}

static void cache_unref(Cache *c)
{
    if (!g_atomic_int_dec_and_test(&c->ref))
        return;
    g_hash_table_unref(c->map);
    g_hash_table_unref(c->pending);
    g_queue_free_full(c->lru, g_free);
    g_free(c);
}

static void cache_drop(Cache *c, const char *path)
{
    Entry *e = g_hash_table_lookup(c->map, path);
    if (!e)
        return;
    c->bytes -= e->bytes;
    GList *l = g_queue_find_custom(c->lru, path, (GCompareFunc)strcmp);
    if (l) {
        g_free(l->data);
        g_queue_delete_link(c->lru, l);
    }
    g_hash_table_remove(c->map, path);
}

static void cache_touch(Cache *c, const char *path)
{
    GList *l = g_queue_find_custom(c->lru, path, (GCompareFunc)strcmp);
    if (l) {
        g_queue_unlink(c->lru, l);
        g_queue_push_head_link(c->lru, l);
    }
}

static void cache_put(Cache *c, const char *path, GdkPixbuf *pb, cairo_surface_t *surf)
{
    cache_drop(c, path);
    Entry *e = g_new(Entry, 1);
    e->pb = pb;
    e->surf = surf;
    e->bytes = (gsize)gdk_pixbuf_get_rowstride(pb) * gdk_pixbuf_get_height(pb) +
               (gsize)cairo_image_surface_get_stride(surf) * cairo_image_surface_get_height(surf);
    g_hash_table_insert(c->map, g_strdup(path), e);
    g_queue_push_head(c->lru, g_strdup(path));
    c->bytes += e->bytes;
    gsize budget = (gsize)settings.cache_mb << 20;
    guint max_entries = settings.preload + 3;
    while (g_queue_get_length(c->lru) > 1 && (c->bytes > budget || g_queue_get_length(c->lru) > max_entries)) {
        char *old = g_queue_peek_tail(c->lru);
        if (!strcmp(old, path))
            break;
        cache_drop(c, old);
    }
}

static Entry *cache_get(Cache *c, const char *path)
{
    Entry *e = g_hash_table_lookup(c->map, path);
    if (e)
        cache_touch(c, path);
    return e;
}

static gboolean job_done(gpointer data)
{
    Job *j = data;
    Cache *c = j->c;
    if (!c->dead) {
        g_hash_table_remove(c->pending, j->path);
        if (j->pb && !g_hash_table_contains(c->map, j->path)) {
            cache_put(c, j->path, j->pb, j->surf);
            j->pb = NULL;
            j->surf = NULL;
        }
    }
    g_clear_object(&j->pb);
    if (j->surf)
        cairo_surface_destroy(j->surf);
    g_free(j->path);
    g_free(j);
    cache_unref(c);
    return G_SOURCE_REMOVE;
}

/* Worker thread: decode and convert for display, both off the main thread. */
static void job_run(gpointer data, gpointer user)
{
    Job *j = data;
    if (!g_atomic_int_get(&j->c->dead)) {
        j->pb = load_image(j->path, NULL);
        if (j->pb)
            j->surf = pixbuf_to_surface(j->pb);
    }
    g_idle_add(job_done, j);
}

static Cache *cache_new(void)
{
    Cache *c = g_new0(Cache, 1);
    c->ref = 1;
    c->map = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, entry_free);
    c->pending = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    c->lru = g_queue_new();
    c->pool = g_thread_pool_new(job_run, NULL, 2, FALSE, NULL);
    return c;
}

static void cache_want(Cache *c, const char *path)
{
    if (g_hash_table_contains(c->map, path)) {
        cache_touch(c, path);
        return;
    }
    if (g_hash_table_contains(c->pending, path))
        return;
    g_hash_table_add(c->pending, g_strdup(path));
    Job *j = g_new0(Job, 1);
    g_atomic_int_inc(&c->ref);
    j->c = c;
    j->path = g_strdup(path);
    g_thread_pool_push(c->pool, j, NULL);
}

static void cache_close(Cache *c)
{
    g_atomic_int_set(&c->dead, 1);
    /* queued jobs still run but skip decoding; the pool frees itself when they finish */
    g_thread_pool_free(c->pool, FALSE, FALSE);
    cache_unref(c);
}

/* ---------- viewer ---------- */

struct Viewer {
    Browser *b;
    GtkWidget *win, *page, *menubar, *area, *status, *bar, *popup;   /* win: the shared main window */
    gulong key_id, state_id;
    GPtrArray *files;
    int index, dir;
    Cache *cache;
    GdkPixbuf *img;
    cairo_surface_t *surf;
    cairo_surface_t *disp;        /* img pre-scaled to the current zoom, for fast redraws */
    double disp_scale;
    GdkPixbuf *preview;           /* live preview while an adjustment dialog is open */
    cairo_surface_t *psurf;
    double pscale;
    GdkPixbuf *lut_proxy;         /* reduced image used by curves/levels previews */
    GSList *undo, *redo;
    GdkPixbuf *clean;             /* the version that matches the file on disk */
    gboolean modified;
    gboolean fit;
    double zoom, cx, cy;
    gboolean panning;
    gboolean peeking, peek_fit;   /* left button held: temporary 100% view, restored on release */
    double peek_zoom, peek_cx, peek_cy;
    double px, py, pcx, pcy;
    gboolean selecting, has_sel;
    double sx0, sy0, sx1, sy1;
    double ratio;
    gboolean fullscreen, show_info;
    guint slide_id;
    guint hist[3][256];
    char *exif, *profile, *err;   /* profile: the info overlay's color profile line */
    goffset fsize;
    /* the current file is a video: a still and a button to play it externally */
    gboolean video;
    cairo_surface_t *vstill;
    GCancellable *vcancel;
    GtkWidget *play_btn;
};

static void update_ui(Viewer *v);

/* ---------- geometry ---------- */

static GtkWindow *vwin(Viewer *v)
{
    return GTK_WINDOW(v->win);
}

static const char *cur_path(Viewer *v)
{
    return v->files->len ? g_ptr_array_index(v->files, v->index) : NULL;
}

static void area_box(Viewer *v, int *bw, int *bh)
{
    *bw = gtk_widget_get_allocated_width(v->area);
    *bh = gtk_widget_get_allocated_height(v->area);
}

static double view_scale(Viewer *v)
{
    if (!v->img)
        return 1.0;
    if (!v->fit)
        return v->zoom;
    int aw, ah;
    area_box(v, &aw, &ah);
    double s = MIN((double)aw / gdk_pixbuf_get_width(v->img), (double)ah / gdk_pixbuf_get_height(v->img));
    return s > 0 ? MIN(s, 1.0) : 1.0;
}

static void origin(Viewer *v, double *ox, double *oy)
{
    double s = view_scale(v);
    int aw, ah;
    area_box(v, &aw, &ah);
    int iw = gdk_pixbuf_get_width(v->img), ih = gdk_pixbuf_get_height(v->img);
    v->cx = iw * s <= aw ? iw / 2.0 : CLAMP(v->cx, aw / (2 * s), iw - aw / (2 * s));
    v->cy = ih * s <= ah ? ih / 2.0 : CLAMP(v->cy, ah / (2 * s), ih - ah / (2 * s));
    *ox = floor(aw / 2.0 - v->cx * s);
    *oy = floor(ah / 2.0 - v->cy * s);
}

static void to_image(Viewer *v, double x, double y, double *ix, double *iy)
{
    double ox, oy, s = view_scale(v);
    origin(v, &ox, &oy);
    *ix = CLAMP((x - ox) / s, 0, gdk_pixbuf_get_width(v->img));
    *iy = CLAMP((y - oy) / s, 0, gdk_pixbuf_get_height(v->img));
}

static gboolean sel_rect(Viewer *v, int *x, int *y, int *w, int *h)
{
    if (!v->has_sel || !v->img)
        return FALSE;
    int iw = gdk_pixbuf_get_width(v->img), ih = gdk_pixbuf_get_height(v->img);
    int x0 = CLAMP((int)round(MIN(v->sx0, v->sx1)), 0, iw), x1 = CLAMP((int)round(MAX(v->sx0, v->sx1)), 0, iw);
    int y0 = CLAMP((int)round(MIN(v->sy0, v->sy1)), 0, ih), y1 = CLAMP((int)round(MAX(v->sy0, v->sy1)), 0, ih);
    if (x1 - x0 < 1 || y1 - y0 < 1)
        return FALSE;
    *x = x0, *y = y0, *w = x1 - x0, *h = y1 - y0;
    return TRUE;
}

static void zoom_at(Viewer *v, double factor, double mx, double my)
{
    if (!v->img)
        return;
    int aw = gtk_widget_get_allocated_width(v->area), ah = gtk_widget_get_allocated_height(v->area);
    double s = view_scale(v), ox, oy;
    origin(v, &ox, &oy);
    double ix = (mx - ox) / s, iy = (my - oy) / s;
    double ns = CLAMP(s * factor, 0.02, 40.0);
    v->fit = FALSE;
    v->zoom = ns;
    v->cx = ix - (mx - aw / 2.0) / ns;
    v->cy = iy - (my - ah / 2.0) / ns;
    update_ui(v);
}

static void zoom_center(Viewer *v, double factor)
{
    zoom_at(v, factor, gtk_widget_get_allocated_width(v->area) / 2.0,
            gtk_widget_get_allocated_height(v->area) / 2.0);
}

/* ---------- state ---------- */

static void set_busy(Viewer *v, gboolean busy)
{
    GdkWindow *w = gtk_widget_get_window(v->win);
    if (!w)
        return;
    GdkCursor *c = busy ? gdk_cursor_new_from_name(gdk_window_get_display(w), "wait") : NULL;
    gdk_window_set_cursor(w, c);
    if (c)
        g_object_unref(c);
    while (busy && gtk_events_pending())
        gtk_main_iteration();
}

static void update_ui(Viewer *v)
{
    const char *path = cur_path(v);
    char *base = path ? g_filename_display_basename(path) : g_strdup("");
    char *title, *status;
    if (v->img) {
        int w = gdk_pixbuf_get_width(v->img), h = gdk_pixbuf_get_height(v->img);
        char *size = g_format_size(v->fsize);
        title = g_strdup_printf("%s%s (%d/%u) – %d×%d – %s", v->modified ? "*" : "", base,
                                v->index + 1, v->files->len, w, h, APP_NAME);
        GString *s = g_string_new(NULL);
        g_string_printf(s, "%s   |   %d × %d (%.1f MP)   |   %s   |   Zoom %.0f%%   |   %d / %u", base, w, h,
                        w * (double)h / 1e6, size,
                        view_scale(v) * 100, v->index + 1, v->files->len);
        int x, y, sw, sh;
        if (sel_rect(v, &x, &y, &sw, &sh))
            g_string_append_printf(s, "   |   Selection %d × %d at (%d, %d)", sw, sh, x, y);
        if (v->modified)
            g_string_append(s, "   |   modified");
        if (v->slide_id)
            g_string_append(s, "   |   slideshow");
        status = g_string_free(s, FALSE);
        g_free(size);
    } else if (v->video) {
        char *size = g_format_size(v->fsize);
        title = g_strdup_printf("%s (%d/%u) – Video – %s", base, v->index + 1, v->files->len, APP_NAME);
        status = g_strdup_printf("%s   |   Video   |   %s   |   %d / %u   |   P or the Play button opens it in "
                                 "the video player", base, size, v->index + 1, v->files->len);
        g_free(size);
    } else {
        title = g_strdup_printf("%s – %s", base, APP_NAME);
        status = g_strdup_printf("%s: %s", base, v->err ? v->err : "no image");
    }
    if (browser_viewer_mode(v->b))
        gtk_window_set_title(vwin(v), title);
    /* Avoid resize loops: only touch the label when the text really changes. */
    if (strcmp(gtk_label_get_text(GTK_LABEL(v->status)), status))
        gtk_label_set_text(GTK_LABEL(v->status), status);
    gtk_widget_queue_draw(v->area);
    g_free(title);
    g_free(status);
    g_free(base);
}

static void clear_disp(Viewer *v)
{
    if (v->disp) {
        cairo_surface_destroy(v->disp);
        v->disp = NULL;
    }
}

/* Marks the current image as the one on disk (after loading or saving). */
static void mark_clean(Viewer *v)
{
    g_clear_object(&v->clean);
    if (v->img)
        v->clean = g_object_ref(v->img);
    v->modified = FALSE;
}

/* Takes ownership of surf (may be NULL to build it from img). */
static void refresh_cache(Viewer *v, cairo_surface_t *surf)
{
    if (v->surf)
        cairo_surface_destroy(v->surf);
    clear_disp(v);
    v->surf = surf ? surf : v->img ? pixbuf_to_surface(v->img) : NULL;
    if (v->img)
        img_histogram(v->img, v->hist);
    v->has_sel = FALSE;
    update_ui(v);
}

/* Replaces the current image; with undoable the old one goes on the undo stack. */
static void set_image(Viewer *v, GdkPixbuf *pb, gboolean undoable)
{
    if (!pb)
        return;
    if (undoable && v->img) {
        v->undo = g_slist_prepend(v->undo, v->img);
        GSList *last = g_slist_nth(v->undo, MAX_UNDO - 1);
        if (last && last->next) {
            g_slist_free_full(last->next, g_object_unref);
            last->next = NULL;
        }
        g_slist_free_full(v->redo, g_object_unref);
        v->redo = NULL;
    } else if (v->img) {
        g_object_unref(v->img);
    }
    v->img = pb;
    v->modified = v->img != v->clean;
    refresh_cache(v, NULL);
}

static void set_preview(Viewer *v, GdkPixbuf *pb, double pscale)
{
    g_clear_object(&v->preview);
    if (v->psurf) {
        cairo_surface_destroy(v->psurf);
        v->psurf = NULL;
    }
    if (pb) {
        v->preview = pb;
        v->pscale = pscale;
        v->psurf = pixbuf_to_surface(pb);
    }
    gtk_widget_queue_draw(v->area);
}

/* A copy of the image at displayed size, so live previews stay fast. */
static GdkPixbuf *make_proxy(Viewer *v, double *pscale)
{
    double s = MIN(view_scale(v), 1.0);
    int iw = gdk_pixbuf_get_width(v->img), ih = gdk_pixbuf_get_height(v->img);
    GdkPixbuf *p = s >= 1.0 ? g_object_ref(v->img)
                            : gdk_pixbuf_scale_simple(v->img, MAX(1, (int)(iw * s + 0.5)),
                                                      MAX(1, (int)(ih * s + 0.5)), GDK_INTERP_BILINEAR);
    *pscale = (double)gdk_pixbuf_get_width(p) / iw;
    return p;
}

/* ---------- loading and preloading ---------- */

static void clear_history(Viewer *v)
{
    g_slist_free_full(v->undo, g_object_unref);
    g_slist_free_full(v->redo, g_object_unref);
    v->undo = v->redo = NULL;
}

/* Queues the next images in the browsing direction, nearest first, plus one behind. */
static void preload(Viewer *v)
{
    int n = v->files->len;
    if (n < 2)
        return;
    for (int k = 1; k <= settings.preload; k++) {
        int i = v->index + v->dir * k;
        if (v->slide_id)
            i = ((i % n) + n) % n;
        if (i >= 0 && i < n && i != v->index && !is_video_file(g_ptr_array_index(v->files, i)))
            cache_want(v->cache, g_ptr_array_index(v->files, i));
    }
    int back = v->index - v->dir;
    if (settings.preload > 0 && back >= 0 && back < n && !is_video_file(g_ptr_array_index(v->files, back)))
        cache_want(v->cache, g_ptr_array_index(v->files, back));
}

static void still_ready(GObject *src, GAsyncResult *res, gpointer data)
{
    GdkPixbuf *pb = g_task_propagate_pointer(G_TASK(res), NULL);
    if (!g_task_had_error(G_TASK(res)) && pb && !g_cancellable_is_cancelled(g_task_get_cancellable(G_TASK(res)))) {
        Viewer *v = data;
        v->vstill = pixbuf_to_surface(pb);
        gtk_widget_queue_draw(v->area);
    }
    if (pb)
        g_object_unref(pb);
}

static void still_thread(GTask *t, gpointer src, gpointer data, GCancellable *c)
{
    g_task_return_pointer(t, video_thumbnail(data, 1024), g_object_unref);
}

static void clear_video(Viewer *v)
{
    if (v->vcancel) {
        g_cancellable_cancel(v->vcancel);
        g_clear_object(&v->vcancel);
    }
    if (v->vstill) {
        cairo_surface_destroy(v->vstill);
        v->vstill = NULL;
    }
    v->video = FALSE;
}

static void viewer_load(Viewer *v)
{
    clear_history(v);
    clear_video(v);
    g_clear_pointer(&v->exif, g_free);
    g_clear_pointer(&v->profile, g_free);
    g_clear_pointer(&v->err, g_free);
    g_clear_object(&v->img);
    g_clear_object(&v->clean);
    v->modified = FALSE;
    v->fit = TRUE;
    const char *path = cur_path(v);
    cairo_surface_t *surf = NULL;
    if (path) {
        Entry *e = is_video_file(path) ? NULL : cache_get(v->cache, path);
        if (is_video_file(path)) {
            v->video = TRUE;   /* the still is made in a worker: Windows takes a moment the first time */
            v->vcancel = g_cancellable_new();
            GTask *t = g_task_new(v->area, v->vcancel, still_ready, v);
            g_task_set_task_data(t, g_strdup(path), g_free);
            g_task_run_in_thread(t, still_thread);
            g_object_unref(t);
        } else if (e) {
            v->img = g_object_ref(e->pb);
            surf = cairo_surface_reference(e->surf);
        } else {
            GError *err = NULL;
            v->img = load_image(path, &err);
            if (v->img) {
                surf = pixbuf_to_surface(v->img);
                cache_put(v->cache, path, g_object_ref(v->img), cairo_surface_reference(surf));
            } else {
                v->err = g_strdup(err ? err->message : "read error");
            }
            g_clear_error(&err);
        }
        v->exif = exif_summary(path);
        if (!v->video)
            v->profile = icc_profile_label(path);
        GStatBuf st;
        v->fsize = g_stat(path, &st) == 0 ? st.st_size : 0;
    }
    mark_clean(v);
    gtk_widget_set_visible(v->play_btn, v->video);
    refresh_cache(v, surf);
    preload(v);
}

/* ---------- saving ---------- */

static gboolean is_jpeg(const char *path)
{
    const char *dot = strrchr(path, '.');
    return dot && (!g_ascii_strcasecmp(dot, ".jpg") || !g_ascii_strcasecmp(dot, ".jpeg") ||
                   !g_ascii_strcasecmp(dot, ".jpe"));
}

/* o NULL = the saved preferences */
static gboolean save_to(Viewer *v, const char *path, const SaveOpts *o)
{
    GError *e = NULL;
    const char *src = cur_path(v);
    /* keep the original EXIF in memory form: the source file may be the one being overwritten */
    char *exif_src = NULL;
    if (src && is_jpeg(src) && is_jpeg(path)) {
        exif_src = g_build_filename(g_get_tmp_dir(), "andview-exif-XXXXXX.jpg", NULL);
        int fd = g_mkstemp(exif_src);
        if (fd >= 0) {
            close(fd);
            GFile *a = g_file_new_for_path(src), *b = g_file_new_for_path(exif_src);
            if (!g_file_copy(a, b, G_FILE_COPY_OVERWRITE, NULL, NULL, NULL, NULL))
                g_clear_pointer(&exif_src, g_free);
            g_object_unref(a);
            g_object_unref(b);
        } else {
            g_clear_pointer(&exif_src, g_free);
        }
    }
    set_busy(v, TRUE);
    gboolean ok = save_pixbuf_opts(v->img, path, NULL, o, cur_path(v), &e);
    if (ok && exif_src)
        meta_copy_exif(exif_src, path, gdk_pixbuf_get_width(v->img), gdk_pixbuf_get_height(v->img));
    set_busy(v, FALSE);
    if (exif_src) {
        g_unlink(exif_src);
        g_free(exif_src);
    }
    if (!ok) {
        msg(vwin(v), GTK_MESSAGE_ERROR, "Could not save the image:\n%s", e->message);
        g_error_free(e);
        return FALSE;
    }
    mark_clean(v);
    cache_drop(v->cache, path);
    GStatBuf st;
    if (g_stat(path, &st) == 0 && path_same(path, cur_path(v)))
        v->fsize = st.st_size;
    browser_refresh_file(v->b, path);
    update_ui(v);
    return TRUE;
}

static gboolean do_save(Viewer *v, gboolean ask)
{
    if (!v->img || !cur_path(v))
        return FALSE;
    char *base = g_filename_display_basename(cur_path(v));
    gboolean go = !ask || confirm(vwin(v), "Overwrite the original file “%s”?", base);
    g_free(base);
    if (!go)
        return FALSE;
    SaveOpts o;   /* the preferences, with the file's own JPEG quality */
    save_opts_current(&o);
    o.quality = jpeg_quality_for(cur_path(v));
    return save_to(v, cur_path(v), &o);
}

/* Returns FALSE if the user cancelled. */
static gboolean confirm_discard(Viewer *v)
{
    if (!v->modified)
        return TRUE;
    GtkWidget *d = gtk_message_dialog_new(vwin(v), GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE,
                                          "The image has been modified. Save the changes?");
    gtk_dialog_add_buttons(GTK_DIALOG(d), "_Don't Save", GTK_RESPONSE_NO, "_Cancel", GTK_RESPONSE_CANCEL,
                           "_Save", GTK_RESPONSE_YES, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_YES);
    int r = gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
    if (r == GTK_RESPONSE_YES)
        return do_save(v, FALSE);
    return r == GTK_RESPONSE_NO;
}

/* ---------- navigation ---------- */

static void go_to(Viewer *v, int idx)
{
    int n = v->files->len;
    if (!n)
        return;
    idx = CLAMP(idx, 0, n - 1);
    if (idx == v->index && (v->img || v->err))
        return;
    if (!confirm_discard(v))
        return;
    v->dir = idx >= v->index ? 1 : -1;
    v->index = idx;
    viewer_load(v);
}

static void act_next(Viewer *v) { go_to(v, v->index + 1); }
static void act_prev(Viewer *v) { go_to(v, v->index - 1); }
static void act_first(Viewer *v) { go_to(v, 0); }
static void act_last(Viewer *v) { go_to(v, (int)v->files->len - 1); }

static gboolean slide_tick(gpointer data)
{
    Viewer *v = data;
    if (v->modified || v->files->len < 2)
        return G_SOURCE_CONTINUE;
    v->dir = 1;
    int n = v->files->len, i = v->index;
    do   /* videos are skipped: they play in another program */
        i = (i + 1) % n;
    while (i != v->index && is_video_file(g_ptr_array_index(v->files, i)));
    v->index = i;
    viewer_load(v);
    return G_SOURCE_CONTINUE;
}

static void slideshow_stop(Viewer *v)
{
    if (v->slide_id) {
        g_source_remove(v->slide_id);
        v->slide_id = 0;
        update_ui(v);
    }
}

static void act_slideshow(Viewer *v)
{
    if (v->slide_id) {
        slideshow_stop(v);
        return;
    }
    if (!v->fullscreen)
        gtk_window_fullscreen(vwin(v));
    v->slide_id = g_timeout_add_seconds(settings.slide_interval, slide_tick, v);
    preload(v);
    update_ui(v);
}

/* ---------- file actions ---------- */

static void act_save(Viewer *v)
{
    if (v->modified)
        do_save(v, TRUE);
}

/* keeps the file name's extension in step with the chosen file type */
static void on_save_format(GtkWidget *opts, gpointer data)
{
    GtkFileChooser *fc = data;
    char *name = gtk_file_chooser_get_current_name(fc);
    if (name && *name) {
        char *n = save_path_with_ext(name, save_opts_widget_format(opts));
        gtk_file_chooser_set_current_name(fc, n);
        g_free(n);
    }
    g_free(name);
}

static void act_save_as(Viewer *v)
{
    if (!v->img)
        return;
    GtkWidget *d = gtk_file_chooser_dialog_new("Save As", vwin(v), GTK_FILE_CHOOSER_ACTION_SAVE,
                                               "_Cancel", GTK_RESPONSE_CANCEL, "_Save", GTK_RESPONSE_ACCEPT, NULL);
    GtkFileChooser *fc = GTK_FILE_CHOOSER(d);
    gtk_file_chooser_set_do_overwrite_confirmation(fc, TRUE);
    char *dir = g_path_get_dirname(cur_path(v)), *base = g_path_get_basename(cur_path(v));
    gtk_file_chooser_set_current_folder(fc, dir);
    gtk_file_chooser_set_current_name(fc, base);

    const char *t = save_type_for_path(cur_path(v));
    GtkWidget *opts = save_opts_widget(save_format_for_type(t) ? t : "jpeg", G_CALLBACK(on_save_format), fc);
    gtk_widget_set_margin_top(opts, 6);
    int src_q = !g_strcmp0(t, "jpeg") ? jpeg_file_quality(cur_path(v)) : 0;
    if (src_q) {
        char *note = g_strdup_printf("The original file was saved at quality %d", src_q);
        save_opts_widget_set_quality(opts, src_q, note);
        g_free(note);
    }
    gtk_file_chooser_set_extra_widget(fc, opts);
    on_save_format(opts, fc);   /* an unwritable source format gets the chosen extension */

    while (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) {
        char *chosen = gtk_file_chooser_get_filename(fc);
        /* a writable extension typed by hand wins, otherwise the chosen type's is added */
        const char *typed = save_type_for_path(chosen);
        const SaveFormat *f = save_format_for_type(typed);
        if (!f || !format_writable(f->type))
            f = save_opts_widget_format(opts);
        char *path = save_path_with_ext(chosen, f);
        gboolean go = TRUE;
        if (strcmp(path, chosen) && g_file_test(path, G_FILE_TEST_EXISTS)) {
            char *b = g_filename_display_basename(path);
            go = confirm(GTK_WINDOW(d), "“%s” already exists. Replace it?", b);
            g_free(b);
        }
        g_free(chosen);
        if (!go) {
            g_free(path);
            continue;
        }
        for (guint i = 0; i < v->files->len; i++)   /* typed in another case: the same file as in the list */
            if (path_same(path, g_ptr_array_index(v->files, i))) {
                g_free(path);
                path = g_strdup(g_ptr_array_index(v->files, i));
                break;
            }
        SaveOpts o;
        save_opts_widget_get(opts, &o);
        SaveOpts keep = o;   /* the source's own quality is not a preference */
        if (src_q && o.quality == src_q)
            keep.quality = settings.jpeg_quality;
        save_opts_remember(&keep);
        gtk_widget_hide(d);
        if (save_to(v, path, &o) && !path_same(path, cur_path(v))) {
            guint i;
            for (i = 0; i < v->files->len; i++)
                if (!strcmp(path, g_ptr_array_index(v->files, i)))
                    break;
            if (i == v->files->len)
                g_ptr_array_insert(v->files, ++v->index, g_strdup(path));
            else
                v->index = i;
            browser_reload(v->b);
            update_ui(v);
        }
        g_free(path);
        break;
    }
    g_free(dir);
    g_free(base);
    gtk_widget_destroy(d);
}

static void act_copy(Viewer *v)
{
    if (v->img)
        gtk_clipboard_set_image(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), v->img);
}

static void act_delete(Viewer *v)
{
    const char *path = cur_path(v);
    if (!path)
        return;
    char *base = g_filename_display_basename(path);
    gboolean go = confirm(vwin(v), "Move “%s” to the Recycle Bin?", base);
    g_free(base);
    if (!go)
        return;
    GError *e = NULL;
    int allow = -1;
    if (!trash_file(vwin(v), path, &allow, &e)) {
        if (e)
            msg(vwin(v), GTK_MESSAGE_ERROR, "Could not delete the file:\n%s", e->message);
        g_clear_error(&e);
        return;
    }
    cache_drop(v->cache, path);
    g_ptr_array_remove_index(v->files, v->index);
    browser_reload(v->b);
    if (!v->files->len) {
        v->modified = FALSE;
        gtk_widget_destroy(v->page);
        return;
    }
    if (v->index >= (int)v->files->len)
        v->index = v->files->len - 1;
    viewer_load(v);
}

static void act_metadata(Viewer *v)
{
    if (cur_path(v))
        metadata_window(vwin(v), cur_path(v));
}

/* The images selected in the browser, or the one shown when nothing is selected there. */
static GPtrArray *batch_files(Viewer *v)
{
    GPtrArray *a = browser_selected(v->b);
    if (!a->len && cur_path(v))
        g_ptr_array_add(a, g_strdup(cur_path(v)));
    return a;
}

static void act_batch_convert(Viewer *v)
{
    slideshow_stop(v);
    GPtrArray *a = batch_files(v);
    if (a->len)
        batch_convert_dialog(vwin(v), a, v->b);
    g_ptr_array_unref(a);
}

static void act_batch_rename(Viewer *v)
{
    slideshow_stop(v);
    GPtrArray *a = batch_files(v);
    if (!a->len) {
        g_ptr_array_unref(a);
        return;
    }
    GPtrArray *old = g_ptr_array_new_with_free_func(g_free);
    for (guint i = 0; i < a->len; i++)
        g_ptr_array_add(old, g_strdup(g_ptr_array_index(a, i)));
    batch_rename_dialog(vwin(v), a, v->b);
    gboolean renamed = FALSE;
    for (guint i = 0; i < a->len; i++) {
        if (!strcmp(g_ptr_array_index(a, i), g_ptr_array_index(old, i)))
            continue;
        for (guint k = 0; k < v->files->len; k++)
            if (!strcmp(g_ptr_array_index(v->files, k), g_ptr_array_index(old, i))) {
                cache_drop(v->cache, g_ptr_array_index(old, i));
                g_free(v->files->pdata[k]);
                v->files->pdata[k] = g_strdup(g_ptr_array_index(a, i));
                renamed = TRUE;
            }
    }
    g_ptr_array_unref(old);
    g_ptr_array_unref(a);
    if (renamed) {
        if (v->modified)
            update_ui(v);
        else
            viewer_load(v);
    }
}

/* Back to browser mode; the viewer keeps its image and edits for when you return. */
static void act_close(Viewer *v)
{
    slideshow_stop(v);
    browser_set_mode(v->b, FALSE, cur_path(v));
}

/* ---------- view actions ---------- */

static void act_fit(Viewer *v) { v->fit = TRUE; update_ui(v); }
static void act_zoom_in(Viewer *v) { zoom_center(v, 1.25); }
static void act_zoom_out(Viewer *v) { zoom_center(v, 0.8); }

static void act_actual(Viewer *v)
{
    if (!v->img)
        return;
    v->fit = FALSE;
    v->zoom = 1.0;
    v->cx = gdk_pixbuf_get_width(v->img) / 2.0;
    v->cy = gdk_pixbuf_get_height(v->img) / 2.0;
    update_ui(v);
}

static void act_fullscreen(Viewer *v)
{
    if (v->fullscreen)
        gtk_window_unfullscreen(vwin(v));
    else
        gtk_window_fullscreen(vwin(v));
}

static void act_play(Viewer *v)
{
    if (v->video) {
        slideshow_stop(v);
        play_external(vwin(v), cur_path(v));
    }
}

static void act_color_board(Viewer *v)
{
    if (!v->img)
        return;
    slideshow_stop(v);
    color_board_open(vwin(v), cur_path(v), v->modified ? v->img : NULL);
}

static void act_info(Viewer *v)
{
    v->show_info = !v->show_info;
    gtk_widget_queue_draw(v->area);
}

/* ---------- editing ---------- */

static void act_undo(Viewer *v)
{
    if (!v->undo)
        return;
    v->redo = g_slist_prepend(v->redo, v->img);
    v->img = v->undo->data;
    v->undo = g_slist_delete_link(v->undo, v->undo);
    v->modified = v->img != v->clean;
    refresh_cache(v, NULL);
}

static void act_redo(Viewer *v)
{
    if (!v->redo)
        return;
    v->undo = g_slist_prepend(v->undo, v->img);
    v->img = v->redo->data;
    v->redo = g_slist_delete_link(v->redo, v->redo);
    v->modified = v->img != v->clean;
    refresh_cache(v, NULL);
}

static void rotate_simple(Viewer *v, GdkPixbufRotation r)
{
    if (v->img)
        set_image(v, gdk_pixbuf_rotate_simple(v->img, r), TRUE);
}

static void act_rot_left(Viewer *v) { rotate_simple(v, GDK_PIXBUF_ROTATE_COUNTERCLOCKWISE); }
static void act_rot_right(Viewer *v) { rotate_simple(v, GDK_PIXBUF_ROTATE_CLOCKWISE); }
static void act_rot_180(Viewer *v) { rotate_simple(v, GDK_PIXBUF_ROTATE_UPSIDEDOWN); }

static void act_flip_h(Viewer *v)
{
    if (v->img)
        set_image(v, gdk_pixbuf_flip(v->img, TRUE), TRUE);
}

static void act_flip_v(Viewer *v)
{
    if (v->img)
        set_image(v, gdk_pixbuf_flip(v->img, FALSE), TRUE);
}

static gboolean need_sel(Viewer *v, int *x, int *y, int *w, int *h)
{
    if (sel_rect(v, x, y, w, h))
        return TRUE;
    msg(vwin(v), GTK_MESSAGE_INFO, "First select an area: hold Shift and drag on the image.");
    return FALSE;
}

static void act_crop(Viewer *v)
{
    int x, y, w, h;
    if (!need_sel(v, &x, &y, &w, &h))
        return;
    GdkPixbuf *sub = gdk_pixbuf_new_subpixbuf(v->img, x, y, w, h);
    GdkPixbuf *c = gdk_pixbuf_copy(sub);
    g_object_unref(sub);
    v->fit = TRUE;
    set_image(v, c, TRUE);
}

static void crop_done(GdkPixbuf *result, gpointer data)
{
    Viewer *v = data;
    v->fit = TRUE;
    set_image(v, result, TRUE);
}

static void crop_saved(const char *path, gpointer data)
{
    Viewer *v = data;
    if (path_same(path, cur_path(v)))
        path = cur_path(v);
    cache_drop(v->cache, path);
    if (path == cur_path(v))
        viewer_load(v);   /* the original was overwritten: show the new file */
    browser_refresh_file(v->b, path);
}

static void act_crop_board(Viewer *v)
{
    if (!v->img)
        return;
    slideshow_stop(v);
    int r[4];
    gboolean sel = sel_rect(v, &r[0], &r[1], &r[2], &r[3]);
    crop_open(vwin(v), v->img, cur_path(v), v->modified, sel ? r : NULL, crop_done, crop_saved, v);
}

static void act_select_all(Viewer *v)
{
    if (!v->img)
        return;
    v->sx0 = v->sy0 = 0;
    v->sx1 = gdk_pixbuf_get_width(v->img);
    v->sy1 = gdk_pixbuf_get_height(v->img);
    v->has_sel = TRUE;
    update_ui(v);
}

static void set_ratio(Viewer *v, double r)
{
    v->ratio = r;
    v->has_sel = FALSE;
    update_ui(v);
}

static void act_ratio_free(Viewer *v) { set_ratio(v, 0); }
static void act_ratio_1_1(Viewer *v) { set_ratio(v, 1.0); }
static void act_ratio_3_2(Viewer *v) { set_ratio(v, 3.0 / 2.0); }
static void act_ratio_4_3(Viewer *v) { set_ratio(v, 4.0 / 3.0); }
static void act_ratio_16_9(Viewer *v) { set_ratio(v, 16.0 / 9.0); }

/* Applies an in-place operation to a copy of the image. */
static void apply_inplace(Viewer *v, void (*op)(GdkPixbuf *))
{
    if (!v->img)
        return;
    set_busy(v, TRUE);
    GdkPixbuf *c = gdk_pixbuf_copy(v->img);
    op(c);
    set_image(v, c, TRUE);
    set_busy(v, FALSE);
}

static void act_gray(Viewer *v) { apply_inplace(v, img_grayscale); }
static void act_sepia(Viewer *v) { apply_inplace(v, img_sepia); }
static void act_negative(Viewer *v) { apply_inplace(v, img_negative); }
static void act_auto_levels(Viewer *v) { apply_inplace(v, img_auto_levels); }

/* One click: stretch levels, a touch of saturation and a light sharpening. */
static void act_auto_enhance(Viewer *v)
{
    if (!v->img)
        return;
    set_busy(v, TRUE);
    GdkPixbuf *c = gdk_pixbuf_copy(v->img);
    img_auto_levels(c);
    img_color(c, 12, 0, 0, 0, 0);
    GdkPixbuf *s = img_unsharp(c, 0.35, 1.0, 3);
    g_object_unref(c);
    set_image(v, s, TRUE);
    set_busy(v, FALSE);
}

static void act_redeye(Viewer *v)
{
    int x, y, w, h;
    if (!need_sel(v, &x, &y, &w, &h))
        return;
    GdkPixbuf *c = gdk_pixbuf_copy(v->img);
    img_redeye(c, x, y, w, h);
    set_image(v, c, TRUE);
}

/* ---------- curves and levels ---------- */

static void lut_preview(gpointer data, guchar lut[3][256])
{
    Viewer *v = data;
    GdkPixbuf *p = gdk_pixbuf_copy(v->lut_proxy);
    img_apply_lut(p, lut);
    set_preview(v, p, v->pscale);
}

static void run_lut_dialog(Viewer *v, gboolean (*dlg)(GtkWindow *, GdkPixbuf *, guchar[3][256], LutPreviewFn, gpointer))
{
    if (!v->img)
        return;
    double ps;
    v->lut_proxy = make_proxy(v, &ps);
    v->pscale = ps;
    guchar lut[3][256];
    gboolean ok = dlg(vwin(v), v->img, lut, lut_preview, v);
    set_preview(v, NULL, 1.0);
    g_clear_object(&v->lut_proxy);
    if (ok) {
        GdkPixbuf *c = gdk_pixbuf_copy(v->img);
        img_apply_lut(c, lut);
        set_image(v, c, TRUE);
    }
}

static void act_curves(Viewer *v) { run_lut_dialog(v, curves_dialog); }
static void act_levels(Viewer *v) { run_lut_dialog(v, levels_dialog); }

/* ---------- retouch window ---------- */

static void retouch_done(GdkPixbuf *result, gpointer data)
{
    set_image(data, result, TRUE);
}

static void open_retouch(Viewer *v, int tool)
{
    if (v->img) {
        slideshow_stop(v);
        retouch_open(vwin(v), v->img, tool, retouch_done, v);
    }
}

static void act_draw(Viewer *v) { open_retouch(v, RETOUCH_DRAW); }
static void act_clone(Viewer *v) { open_retouch(v, RETOUCH_CLONE); }
static void act_heal(Viewer *v) { open_retouch(v, RETOUCH_HEAL); }

/* ---------- parameter dialogs with live preview ---------- */

typedef struct { const char *label; double min, max, def, step; int digits; const char *section; } Param;
/* scale < 1 when working on the reduced preview, so pixel radii can be adapted */
typedef GdkPixbuf *(*ParamFn)(GdkPixbuf *src, const double *val, const GdkRGBA *color, double scale);
/* optional extras: a strip drawn from the current values, and a preview-only toggle whose
 * state is passed as val[n] (it is always 0 for the final result) */
typedef void (*ParamDraw)(cairo_t *cr, int w, int h, const double *val);
typedef struct { ParamDraw draw; int draw_h; const char *toggle; } ParamExtra;

typedef struct {
    Viewer *v;
    const Param *p;
    int n;
    ParamFn fn;
    GtkWidget *scale[12], *color, *strip, *toggle;
    ParamDraw draw;
    GdkPixbuf *proxy;
    double pscale;
    guint idle;
} ParamDlg;

static void pd_values(ParamDlg *d, double *val, GdkRGBA *col)
{
    for (int i = 0; i < d->n; i++)
        val[i] = gtk_range_get_value(GTK_RANGE(d->scale[i]));
    val[d->n] = d->toggle && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(d->toggle));
    if (d->color)
        gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(d->color), col);
    else
        *col = (GdkRGBA){0, 0, 0, 1};
}

static gboolean pd_update(gpointer data)
{
    ParamDlg *d = data;
    double val[13];
    GdkRGBA col;
    d->idle = 0;
    if (d->strip)
        gtk_widget_queue_draw(d->strip);
    pd_values(d, val, &col);
    set_preview(d->v, d->fn(d->proxy, val, &col, d->pscale), d->pscale);
    return G_SOURCE_REMOVE;
}

static void pd_changed(GtkWidget *w, ParamDlg *d)
{
    if (!d->idle)
        d->idle = g_idle_add(pd_update, d);
}

static gboolean pd_draw(GtkWidget *w, cairo_t *cr, ParamDlg *d)
{
    double val[13];
    GdkRGBA col;
    pd_values(d, val, &col);
    d->draw(cr, gtk_widget_get_allocated_width(w), gtk_widget_get_allocated_height(w), val);
    return TRUE;
}

static void run_param_dialog_ex(Viewer *v, const char *title, const Param *p, int n,
                                const GdkRGBA *defcol, ParamFn fn, const ParamExtra *ex)
{
    if (!v->img)
        return;
    ParamDlg d = {.v = v, .p = p, .n = n, .fn = fn};
    GtkWidget *dlg = gtk_dialog_new_with_buttons(title, vwin(v), GTK_DIALOG_DESTROY_WITH_PARENT,
                                                 "_Reset", 1, "_Cancel", GTK_RESPONSE_CANCEL,
                                                 "_OK", GTK_RESPONSE_OK, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(dlg), GTK_RESPONSE_OK);
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    gtk_container_set_border_width(GTK_CONTAINER(grid), 12);
    int row = 0;
    for (int i = 0; i < n; i++) {
        if (p[i].section) {
            GtkWidget *h = gtk_label_new(NULL);
            char *mk = g_markup_printf_escaped("<b>%s</b>", p[i].section);
            gtk_label_set_markup(GTK_LABEL(h), mk);
            g_free(mk);
            gtk_widget_set_halign(h, GTK_ALIGN_START);
            if (row)
                gtk_widget_set_margin_top(h, 6);
            gtk_grid_attach(GTK_GRID(grid), h, 0, row++, 2, 1);
        }
        GtkWidget *l = gtk_label_new(p[i].label);
        gtk_widget_set_halign(l, GTK_ALIGN_START);
        GtkWidget *s = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, p[i].min, p[i].max, p[i].step);
        gtk_scale_set_digits(GTK_SCALE(s), p[i].digits);
        gtk_scale_set_value_pos(GTK_SCALE(s), GTK_POS_RIGHT);
        gtk_range_set_value(GTK_RANGE(s), p[i].def);
        gtk_scale_add_mark(GTK_SCALE(s), p[i].def, GTK_POS_BOTTOM, NULL);
        gtk_widget_set_size_request(s, 340, -1);
        gtk_widget_set_hexpand(s, TRUE);
        g_signal_connect(s, "value-changed", G_CALLBACK(pd_changed), &d);
        gtk_grid_attach(GTK_GRID(grid), l, 0, row, 1, 1);
        gtk_grid_attach(GTK_GRID(grid), s, 1, row++, 1, 1);
        d.scale[i] = s;
    }
    if (ex && ex->draw) {
        d.draw = ex->draw;
        d.strip = gtk_drawing_area_new();
        gtk_widget_set_size_request(d.strip, -1, ex->draw_h);
        gtk_widget_set_margin_top(d.strip, 6);
        g_signal_connect(d.strip, "draw", G_CALLBACK(pd_draw), &d);
        gtk_grid_attach(GTK_GRID(grid), d.strip, 0, row++, 2, 1);
    }
    if (ex && ex->toggle) {
        d.toggle = gtk_check_button_new_with_mnemonic(ex->toggle);
        g_signal_connect(d.toggle, "toggled", G_CALLBACK(pd_changed), &d);
        gtk_grid_attach(GTK_GRID(grid), d.toggle, 0, row++, 2, 1);
    }
    if (defcol) {
        GtkWidget *l = gtk_label_new("Color");
        gtk_widget_set_halign(l, GTK_ALIGN_START);
        d.color = gtk_color_button_new_with_rgba(defcol);
        gtk_widget_set_halign(d.color, GTK_ALIGN_START);
        g_signal_connect(d.color, "color-set", G_CALLBACK(pd_changed), &d);
        gtk_grid_attach(GTK_GRID(grid), l, 0, row, 1, 1);
        gtk_grid_attach(GTK_GRID(grid), d.color, 1, row++, 1, 1);
    }
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dlg))), grid, TRUE, TRUE, 0);
    gtk_widget_show_all(dlg);

    d.proxy = make_proxy(v, &d.pscale);
    pd_update(&d);

    int r;
    while ((r = dialog_run(GTK_DIALOG(dlg))) == 1)
        for (int i = 0; i < n; i++)
            gtk_range_set_value(GTK_RANGE(d.scale[i]), p[i].def);
    if (d.idle)
        g_source_remove(d.idle);
    double val[13];
    GdkRGBA col;
    pd_values(&d, val, &col);
    val[n] = 0;
    gtk_widget_destroy(dlg);
    set_preview(v, NULL, 1.0);
    g_object_unref(d.proxy);
    if (r == GTK_RESPONSE_OK) {
        set_busy(v, TRUE);
        set_image(v, fn(v->img, val, &col, 1.0), TRUE);
        set_busy(v, FALSE);
    }
}

static void run_param_dialog(Viewer *v, const char *title, const Param *p, int n,
                             const GdkRGBA *defcol, ParamFn fn)
{
    run_param_dialog_ex(v, title, p, n, defcol, fn, NULL);
}

static GdkPixbuf *fn_lighting(GdkPixbuf *s, const double *val, const GdkRGBA *c, double k)
{
    GdkPixbuf *o = gdk_pixbuf_copy(s);
    img_lighting(o, val[0], val[1], val[2]);
    return o;
}

static GdkPixbuf *fn_color(GdkPixbuf *s, const double *val, const GdkRGBA *c, double k)
{
    GdkPixbuf *o = gdk_pixbuf_copy(s);
    img_color(o, val[0], val[1], val[2], val[3], val[4]);
    return o;
}

static GdkPixbuf *fn_sharpen(GdkPixbuf *s, const double *val, const GdkRGBA *c, double k)
{
    return img_unsharp(s, val[0] / 100.0, MAX(0.3, val[1] * k), (int)val[2]);
}

static GdkPixbuf *fn_clarity(GdkPixbuf *s, const double *val, const GdkRGBA *c, double k)
{
    return img_clarity(s, val[0] / 100.0, MAX(2.0, val[1] * k));
}

static GdkPixbuf *fn_blur(GdkPixbuf *s, const double *val, const GdkRGBA *c, double k)
{
    return img_blur(s, val[0] * k);
}

/* Strength sets the noise level removed (100% = 30 levels), Detail how alike two areas must be
 * to be averaged, Radius how far similar areas are looked for (scaled on the preview). */
static GdkPixbuf *fn_denoise(GdkPixbuf *s, const double *val, const GdkRGBA *c, double k)
{
    return img_nlmeans(s, val[0] * 0.3, MAX(1, (int)lround(val[2] * k)), val[1] / 100.0);
}

/* slider order in the Shadows / Highlights dialog */
static ShadowsHL sh_params(const double *val, double k)
{
    return (ShadowsHL){val[0], val[1], val[2], val[3], MAX(1.0, val[4] * k), val[5], val[6]};
}

static GdkPixbuf *fn_shadows(GdkPixbuf *s, const double *val, const GdkRGBA *c, double k)
{
    ShadowsHL sh = sh_params(val, k);
    return img_shadows_highlights(s, &sh, val[7] != 0);
}

/* Tonal strip: the gray scale 0..255 with the reach of each correction drawn over it,
 * shadows in blue from the left, highlights in orange from the right. */
static void draw_sh_strip(cairo_t *cr, int w, int h, const double *val)
{
    ShadowsHL sh = sh_params(val, 1.0);
    int gh = h - 14;
    cairo_pattern_t *g = cairo_pattern_create_linear(0, 0, w, 0);
    cairo_pattern_add_color_stop_rgb(g, 0, 0, 0, 0);
    cairo_pattern_add_color_stop_rgb(g, 1, 1, 1, 1);
    cairo_rectangle(cr, 0, 0, w, gh);
    cairo_set_source(cr, g);
    cairo_fill(cr);
    cairo_pattern_destroy(g);
    for (int dark = 1; dark >= 0; dark--) {
        cairo_move_to(cr, 0, gh);
        for (int x = 0; x <= w; x++)
            cairo_line_to(cr, x, gh - (gh - 2) * sh_weight(&sh, (double)x / w, dark));
        cairo_line_to(cr, w, gh);
        cairo_close_path(cr);
        if (dark)
            cairo_set_source_rgba(cr, 0.25, 0.55, 1.0, 0.55);
        else
            cairo_set_source_rgba(cr, 1.0, 0.6, 0.15, 0.55);
        cairo_fill(cr);
    }
    cairo_set_line_width(cr, 2);
    double xs = sh.shadow_range / 255.0 * w, xh = sh.highlight_range / 255.0 * w;
    cairo_set_source_rgb(cr, 0.25, 0.55, 1.0);
    cairo_move_to(cr, xs, 0);
    cairo_line_to(cr, xs, h);
    cairo_stroke(cr);
    cairo_set_source_rgb(cr, 1.0, 0.6, 0.15);
    cairo_move_to(cr, xh, 0);
    cairo_line_to(cr, xh, h);
    cairo_stroke(cr);
    cairo_rectangle(cr, 0.5, 0.5, w - 1, gh - 1);
    cairo_set_source_rgb(cr, 0.5, 0.5, 0.5);
    cairo_set_line_width(cr, 1);
    cairo_stroke(cr);
}

static GdkPixbuf *fn_border(GdkPixbuf *s, const double *val, const GdkRGBA *c, double k)
{
    return img_border(s, MAX(1, (int)(val[0] * k + 0.5)), c);
}

static GdkPixbuf *fn_vignette(GdkPixbuf *s, const double *val, const GdkRGBA *c, double k)
{
    GdkPixbuf *o = gdk_pixbuf_copy(s);
    img_vignette(o, val[0], val[1]);
    return o;
}

static void act_lighting(Viewer *v)
{
    static const Param p[] = {
        {"Brightness", -100, 100, 0, 1, 0, NULL},
        {"Contrast", -100, 100, 0, 1, 0, NULL},
        {"Gamma", 0.1, 4.0, 1.0, 0.01, 2, NULL},
    };
    run_param_dialog(v, "Lighting: Brightness, Contrast, Gamma", p, G_N_ELEMENTS(p), NULL, fn_lighting);
}

static void act_colors(Viewer *v)
{
    static const Param p[] = {
        {"Saturation", -100, 100, 0, 1, 0, NULL},
        {"Hue", -180, 180, 0, 1, 0, NULL},
        {"Red", -100, 100, 0, 1, 0, NULL},
        {"Green", -100, 100, 0, 1, 0, NULL},
        {"Blue", -100, 100, 0, 1, 0, NULL},
    };
    run_param_dialog(v, "Adjust Colors", p, G_N_ELEMENTS(p), NULL, fn_color);
}

static void act_shadows(Viewer *v)
{
    static const Param p[] = {
        {"Amount (lift dark areas)", -100, 100, 0, 1, 0, "Shadows"},
        {"Range (up to level)", 10, 245, 128, 1, 0, NULL},
        {"Amount (recover bright areas)", -100, 100, 0, 1, 0, "Highlights"},
        {"Range (from level)", 10, 245, 128, 1, 0, NULL},
        {"Radius (px)", 5, 200, 40, 1, 0, "Tone"},
        {"Contrast (midtones)", -100, 100, 0, 1, 0, NULL},
        {"Saturation", -100, 100, 0, 1, 0, NULL},
    };
    static const ParamExtra ex = {draw_sh_strip, 40, "Show affected _areas (shadows blue, highlights orange)"};
    run_param_dialog_ex(v, "Shadows / Highlights", p, G_N_ELEMENTS(p), NULL, fn_shadows, &ex);
}

static void act_sharpen(Viewer *v)
{
    static const Param p[] = {
        {"Amount (%)", 0, 300, 80, 1, 0, NULL},
        {"Radius (px)", 0.3, 10, 1.0, 0.1, 1, NULL},
        {"Threshold", 0, 50, 2, 1, 0, NULL},
    };
    run_param_dialog(v, "Sharpen (Unsharp Mask)", p, G_N_ELEMENTS(p), NULL, fn_sharpen);
}

static void act_clarity(Viewer *v)
{
    static const Param p[] = {
        {"Amount (%)", 0, 200, 60, 1, 0, NULL},
        {"Radius (px)", 5, 80, 25, 1, 0, NULL},
    };
    run_param_dialog(v, "Clarity (Local Contrast)", p, G_N_ELEMENTS(p), NULL, fn_clarity);
}

static void act_blur(Viewer *v)
{
    static const Param p[] = {{"Radius (px)", 0.5, 50, 3, 0.1, 1, NULL}};
    run_param_dialog(v, "Blur", p, G_N_ELEMENTS(p), NULL, fn_blur);
}

static void act_denoise(Viewer *v)
{
    static const Param p[] = {
        {"Strength (%)", 0, 100, 30, 1, 0, NULL},
        {"Detail (%)", 0, 100, 50, 1, 0, NULL},
        {"Radius (px)", 2, 10, 3, 1, 0, NULL},
    };
    run_param_dialog(v, "Noise Reduction", p, G_N_ELEMENTS(p), NULL, fn_denoise);
}

static void rotate_done(GdkPixbuf *result, gpointer data)
{
    Viewer *v = data;
    v->fit = TRUE;
    set_image(v, result, TRUE);
}

static void act_rotate_free(Viewer *v)
{
    if (!v->img)
        return;
    slideshow_stop(v);
    rotate_open(vwin(v), v->img, rotate_done, v);
}

static void act_measure(Viewer *v)
{
    if (!v->img)
        return;
    slideshow_stop(v);
    measure_open(vwin(v), v->img, cur_path(v), retouch_done, v);
}

static void act_qr(Viewer *v)
{
    if (!v->img)
        return;
    slideshow_stop(v);
    int r[4];
    gboolean sel = sel_rect(v, &r[0], &r[1], &r[2], &r[3]);
    qr_board_open(vwin(v), v->img, sel ? r : NULL);
}

static void act_lab(Viewer *v)
{
    if (!v->img)
        return;
    slideshow_stop(v);
    lab_open(vwin(v), v->img, retouch_done, v);
}

static void act_border(Viewer *v)
{
    static const Param p[] = {{"Width (px)", 1, 300, 20, 1, 0, NULL}};
    GdkRGBA white = {1, 1, 1, 1};
    run_param_dialog(v, "Add Border", p, G_N_ELEMENTS(p), &white, fn_border);
}

static void act_vignette(Viewer *v)
{
    static const Param p[] = {
        {"Amount", 0, 100, 50, 1, 0, NULL},
        {"Clear center (%)", 0, 95, 40, 1, 0, NULL},
    };
    run_param_dialog(v, "Vignette", p, G_N_ELEMENTS(p), NULL, fn_vignette);
}

/* ---------- resize and text ---------- */

typedef struct { GtkWidget *w, *h, *pct, *keep; int iw, ih; gboolean lock; } ResizeDlg;

static void rs_set(ResizeDlg *d, double w, double h)
{
    d->lock = TRUE;
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(d->w), round(w));
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(d->h), round(h));
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(d->pct), w * 100.0 / d->iw);
    d->lock = FALSE;
}

static void rs_w(GtkSpinButton *s, ResizeDlg *d)
{
    if (d->lock)
        return;
    double w = gtk_spin_button_get_value(s);
    gboolean keep = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(d->keep));
    rs_set(d, w, keep ? w * d->ih / d->iw : gtk_spin_button_get_value(GTK_SPIN_BUTTON(d->h)));
}

static void rs_h(GtkSpinButton *s, ResizeDlg *d)
{
    if (d->lock)
        return;
    double h = gtk_spin_button_get_value(s);
    gboolean keep = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(d->keep));
    rs_set(d, keep ? h * d->iw / d->ih : gtk_spin_button_get_value(GTK_SPIN_BUTTON(d->w)), h);
}

static void rs_pct(GtkSpinButton *s, ResizeDlg *d)
{
    if (d->lock)
        return;
    double p = gtk_spin_button_get_value(s) / 100.0;
    rs_set(d, d->iw * p, d->ih * p);
}

static GtkWidget *grid_row(GtkWidget *grid, int row, const char *label, GtkWidget *w)
{
    GtkWidget *l = gtk_label_new(label);
    gtk_widget_set_halign(l, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(grid), l, 0, row, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), w, 1, row, 1, 1);
    return w;
}

static GtkWidget *new_grid(void)
{
    GtkWidget *g = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(g), 6);
    gtk_grid_set_column_spacing(GTK_GRID(g), 12);
    gtk_container_set_border_width(GTK_CONTAINER(g), 12);
    return g;
}

static void act_resize(Viewer *v)
{
    if (!v->img)
        return;
    ResizeDlg d = {.iw = gdk_pixbuf_get_width(v->img), .ih = gdk_pixbuf_get_height(v->img)};
    GtkWidget *dlg = gtk_dialog_new_with_buttons("Resize", vwin(v), GTK_DIALOG_DESTROY_WITH_PARENT,
                                                 "_Cancel", GTK_RESPONSE_CANCEL, "_OK", GTK_RESPONSE_OK, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(dlg), GTK_RESPONSE_OK);
    GtkWidget *g = new_grid();
    d.w = grid_row(g, 0, "Width (px)", gtk_spin_button_new_with_range(1, 30000, 1));
    d.h = grid_row(g, 1, "Height (px)", gtk_spin_button_new_with_range(1, 30000, 1));
    d.pct = grid_row(g, 2, "Percent", gtk_spin_button_new_with_range(1, 1000, 1));
    gtk_spin_button_set_digits(GTK_SPIN_BUTTON(d.pct), 1);
    d.keep = gtk_check_button_new_with_label("Keep aspect ratio");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(d.keep), TRUE);
    gtk_grid_attach(GTK_GRID(g), d.keep, 1, 3, 1, 1);
    GtkWidget *q = gtk_combo_box_text_new();
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(q), "High quality (slower)");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(q), "Bilinear (fast)");
    gtk_combo_box_set_active(GTK_COMBO_BOX(q), 0);
    grid_row(g, 4, "Filter", q);
    rs_set(&d, d.iw, d.ih);
    g_signal_connect(d.w, "value-changed", G_CALLBACK(rs_w), &d);
    g_signal_connect(d.h, "value-changed", G_CALLBACK(rs_h), &d);
    g_signal_connect(d.pct, "value-changed", G_CALLBACK(rs_pct), &d);
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dlg))), g, TRUE, TRUE, 0);
    gtk_widget_show_all(dlg);

    if (dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_OK) {
        int w = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(d.w));
        int h = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(d.h));
        gboolean hq = gtk_combo_box_get_active(GTK_COMBO_BOX(q)) == 0;
        gtk_widget_destroy(dlg);
        if (w != d.iw || h != d.ih) {
            set_busy(v, TRUE);
            set_image(v, hq ? img_resize(v->img, w, h) : gdk_pixbuf_scale_simple(v->img, w, h, GDK_INTERP_BILINEAR), TRUE);
            set_busy(v, FALSE);
        }
        return;
    }
    gtk_widget_destroy(dlg);
}

static void act_text(Viewer *v)
{
    static char *last_font;
    static GdkRGBA last_col = {1, 1, 1, 1};
    if (!v->img)
        return;
    int rect[4];
    gboolean has_sel = sel_rect(v, &rect[0], &rect[1], &rect[2], &rect[3]);

    GtkWidget *dlg = gtk_dialog_new_with_buttons("Add Text", vwin(v), GTK_DIALOG_DESTROY_WITH_PARENT,
                                                 "_Cancel", GTK_RESPONSE_CANCEL, "_OK", GTK_RESPONSE_OK, NULL);
    GtkWidget *g = new_grid();
    GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
    GtkWidget *tv = gtk_text_view_new();
    gtk_container_add(GTK_CONTAINER(sw), tv);
    gtk_widget_set_size_request(sw, 340, 80);
    grid_row(g, 0, "Text", sw);
    GtkWidget *font = grid_row(g, 1, "Font (size in px)",
                               gtk_font_button_new_with_font(last_font ? last_font : "Sans Bold 48"));
    GtkWidget *col = grid_row(g, 2, "Color", gtk_color_button_new_with_rgba(&last_col));
    gtk_color_chooser_set_use_alpha(GTK_COLOR_CHOOSER(col), TRUE);
    GtkWidget *pos = gtk_combo_box_text_new();
    const char *pos_names[] = {"Top left", "Top right", "Bottom left", "Bottom right", "Center", "At selection"};
    for (int i = 0; i < (has_sel ? 6 : 5); i++)
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(pos), pos_names[i]);
    gtk_combo_box_set_active(GTK_COMBO_BOX(pos), has_sel ? 5 : 3);
    grid_row(g, 3, "Position", pos);
    GtkWidget *shadow = gtk_check_button_new_with_label("Drop shadow");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(shadow), TRUE);
    gtk_grid_attach(GTK_GRID(g), shadow, 1, 4, 1, 1);
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dlg))), g, TRUE, TRUE, 0);
    gtk_widget_show_all(dlg);

    if (dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_OK) {
        GtkTextBuffer *buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(tv));
        GtkTextIter a, b;
        gtk_text_buffer_get_bounds(buf, &a, &b);
        char *text = gtk_text_buffer_get_text(buf, &a, &b, FALSE);
        g_free(last_font);
        last_font = gtk_font_chooser_get_font(GTK_FONT_CHOOSER(font));
        gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(col), &last_col);
        if (*text)
            set_image(v, img_text(v->img, text, last_font, &last_col, gtk_combo_box_get_active(GTK_COMBO_BOX(pos)),
                                  has_sel ? rect : NULL,
                                  gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(shadow))), TRUE);
        g_free(text);
    }
    gtk_widget_destroy(dlg);
}

static void act_about(Viewer *v) { about_dialog(vwin(v)); }

static void act_help(Viewer *v)
{
    msg(vwin(v), GTK_MESSAGE_INFO,
        "Navigation\n"
        "  Right, Page Down, Space, mouse wheel: next image\n"
        "  Left, Page Up, Backspace, mouse wheel: previous image\n"
        "  Home / End: first / last\n"
        "  Ctrl+wheel, + / -: zoom    0: fit    1: actual size\n"
        "  Enter, F, F11, double-click: full screen\n"
        "  S: slideshow    I: info and histogram    E: metadata\n"
        "  Esc: clear selection / stop slideshow / back to the browser (also Ctrl+W)\n\n"
        "Mouse\n"
        "  Hold left button: view at 100%% and drag to look around;\n"
        "  release to return to the previous view.\n"
        "  Shift+drag: select an area.    Middle button drag: pan.\n"
        "  Right button: full menu.\n\n"
        "Editing\n"
        "  L / R: rotate    H / V: flip    X: crop board (lossless JPEG crop)\n"
        "  Ctrl+Shift+X: crop to the Shift+drag selection\n"
        "  Ctrl+Shift+R: rotate / straighten board (grid, straighten line, auto crop)\n"
        "  A: color analysis board (sampled RGB, HSV, LAB, LCH, XYZ, CIE xy, export)\n"
        "  D: retouch board (C: on the clone stamp, Ctrl+H: on the healing brush)\n"
        "  P: play a video in the system's video player\n"
        "  Ctrl+M: curves    Ctrl+L: levels    Ctrl+E: auto enhance\n"
        "  Ctrl+Shift+H: shadows / highlights\n"
        "  Ctrl+Shift+L: edit lab (edges, blur / sharpen, channels)\n"
        "  M: measure board (distances from the sensor size)\n"
        "  Q: QR code board (read a QR code, open its link after asking)\n"
        "  Ctrl+Z / Ctrl+Y: undo / redo    Ctrl+S: save\n\n"
        "Images in the folder are preloaded in the background, so browsing\n"
        "with the mouse wheel is instant.");
}

/* ---------- menus ---------- */

static const VItem m_file[] = {
    {"_Save", GDK_KEY_s, GDK_CONTROL_MASK, act_save},
    {"Save _As…", GDK_KEY_s, GDK_CONTROL_MASK | GDK_SHIFT_MASK, act_save_as},
    {"-", 0, 0, NULL},
    {"_Copy to Clipboard", GDK_KEY_c, GDK_CONTROL_MASK, act_copy},
    {"Move to Recycle _Bin", GDK_KEY_Delete, 0, act_delete},
    {"_Metadata (EXIF, GPS, XMP)…", GDK_KEY_e, 0, act_metadata},
    {"-", 0, 0, NULL},
    {"Back to Bro_wser", GDK_KEY_w, GDK_CONTROL_MASK, act_close},
    {NULL, 0, 0, NULL},
};

static const VItem m_edit[] = {
    {"_Undo", GDK_KEY_z, GDK_CONTROL_MASK, act_undo},
    {"_Redo", GDK_KEY_y, GDK_CONTROL_MASK, act_redo},
    {"-", 0, 0, NULL},
    {"Select _All", GDK_KEY_a, GDK_CONTROL_MASK, act_select_all},
    {"Selection: Free", 0, 0, act_ratio_free},
    {"Selection: 1:1", 0, 0, act_ratio_1_1},
    {"Selection: 3:2", 0, 0, act_ratio_3_2},
    {"Selection: 4:3", 0, 0, act_ratio_4_3},
    {"Selection: 16:9", 0, 0, act_ratio_16_9},
    {"Cro_p to Selection", GDK_KEY_x, GDK_CONTROL_MASK | GDK_SHIFT_MASK, act_crop},
    {"Remove Red _Eye (Selection)", GDK_KEY_y, 0, act_redeye},
    {"-", 0, 0, NULL},
    {"Re_size…", GDK_KEY_r, GDK_CONTROL_MASK, act_resize},
    {"Rotate _Left", GDK_KEY_l, 0, act_rot_left},
    {"Rotate R_ight", GDK_KEY_r, 0, act_rot_right},
    {"Rotate 180°", 0, 0, act_rot_180},
    {"Flip _Horizontal", GDK_KEY_h, 0, act_flip_h},
    {"Flip _Vertical", GDK_KEY_v, 0, act_flip_v},
    {"-", 0, 0, NULL},
    {"Add _Text…", GDK_KEY_t, GDK_CONTROL_MASK, act_text},
    {"Add _Border…", GDK_KEY_d, GDK_CONTROL_MASK, act_border},
    {NULL, 0, 0, NULL},
};

static const VItem m_adjust[] = {
    {"Auto _Enhance", GDK_KEY_e, GDK_CONTROL_MASK, act_auto_enhance},
    {"_Auto Levels", GDK_KEY_a, GDK_CONTROL_MASK | GDK_SHIFT_MASK, act_auto_levels},
    {"-", 0, 0, NULL},
    {"_Lighting (Brightness, Contrast, Gamma)…", GDK_KEY_j, GDK_CONTROL_MASK, act_lighting},
    {"S_hadows / Highlights…", GDK_KEY_h, GDK_CONTROL_MASK | GDK_SHIFT_MASK, act_shadows},
    {"_Curves…", GDK_KEY_m, GDK_CONTROL_MASK, act_curves},
    {"Le_vels…", GDK_KEY_l, GDK_CONTROL_MASK, act_levels},
    {"Adjust C_olors (Saturation, Hue, RGB)…", GDK_KEY_u, GDK_CONTROL_MASK, act_colors},
    {"-", 0, 0, NULL},
    {"_Sharpen…", GDK_KEY_k, GDK_CONTROL_MASK, act_sharpen},
    {"Clarit_y (Local Contrast)…", GDK_KEY_k, GDK_CONTROL_MASK | GDK_SHIFT_MASK, act_clarity},
    {"_Blur…", GDK_KEY_b, GDK_CONTROL_MASK, act_blur},
    {"_Noise Reduction…", GDK_KEY_n, GDK_CONTROL_MASK, act_denoise},
    {"V_ignette…", GDK_KEY_v, GDK_CONTROL_MASK | GDK_SHIFT_MASK, act_vignette},
    {"-", 0, 0, NULL},
    {"_Grayscale", GDK_KEY_g, GDK_CONTROL_MASK, act_gray},
    {"Se_pia", 0, 0, act_sepia},
    {"Nega_tive", GDK_KEY_n, GDK_CONTROL_MASK | GDK_SHIFT_MASK, act_negative},
    {NULL, 0, 0, NULL},
};

static const VItem m_view[] = {
    {"_Next", GDK_KEY_Right, 0, act_next},
    {"_Previous", GDK_KEY_Left, 0, act_prev},
    {"_First", GDK_KEY_Home, 0, act_first},
    {"_Last", GDK_KEY_End, 0, act_last},
    {"-", 0, 0, NULL},
    {"Fi_t to Window", GDK_KEY_0, 0, act_fit},
    {"_Actual Size (100%)", GDK_KEY_1, 0, act_actual},
    {"Zoom _In", GDK_KEY_plus, 0, act_zoom_in},
    {"Zoom _Out", GDK_KEY_minus, 0, act_zoom_out},
    {"-", 0, 0, NULL},
    {"Full _Screen", GDK_KEY_f, 0, act_fullscreen},
    {"Slides_how", GDK_KEY_s, 0, act_slideshow},
    {"Info and Histo_gram", GDK_KEY_i, 0, act_info},
    {"Pla_y Video Externally", GDK_KEY_p, 0, act_play},
    {NULL, 0, 0, NULL},
};

/* every board (a window of its own) is here, once */
static const VItem m_tools[] = {
    {"_Crop Board (Crop, Lossless JPEG Save)…", GDK_KEY_x, 0, act_crop_board},
    {"R_otate / Straighten Board (Grid, Auto Crop)…", GDK_KEY_r, GDK_CONTROL_MASK | GDK_SHIFT_MASK, act_rotate_free},
    {"_Retouch Board (Draw, Clone, Heal, Brushes)…", GDK_KEY_d, 0, act_draw},
    {"Edit _Lab (Edges, Blur/Sharpen, Channels)…", GDK_KEY_l, GDK_CONTROL_MASK | GDK_SHIFT_MASK, act_lab},
    {"Color _Analysis Board (RGB, LAB, LCH, XYZ, CIE xy)…", GDK_KEY_a, 0, act_color_board},
    {"_Measure Board (Distances from Sensor Size)…", GDK_KEY_m, 0, act_measure},
    {"_QR Code Board (Read QR Codes)…", GDK_KEY_q, 0, act_qr},
    {"-", 0, 0, NULL},
    {"_Batch Convert Selected…", 0, 0, act_batch_convert},
    {"Batch Re_name Selected…", 0, 0, act_batch_rename},
    {NULL, 0, 0, NULL},
};

static const VItem m_help[] = {
    {"_Keyboard Shortcuts", GDK_KEY_F1, 0, act_help},
    {"_About", 0, 0, act_about},
    {NULL, 0, 0, NULL},
};

/* shortcuts without a menu entry of their own: the retouch board opened on another tool */
static const VItem m_keys[] = {
    {"Clone Stamp", GDK_KEY_c, 0, act_clone},
    {"Healing Brush", GDK_KEY_h, GDK_CONTROL_MASK, act_heal},
    {NULL, 0, 0, NULL},
};

static const VMenu menus[] = {
    {"_File", m_file}, {"_Edit", m_edit}, {"_Adjust", m_adjust},
    {"_View", m_view}, {"_Tools", m_tools}, {"_Help", m_help},
};

static void on_menu_item(GtkMenuItem *mi, gpointer data)
{
    const VItem *it = data;
    it->fn(g_object_get_data(G_OBJECT(mi), "viewer"));
}

static void build_menus(Viewer *v, GtkMenuShell *shell)
{
    for (gsize m = 0; m < G_N_ELEMENTS(menus); m++) {
        GtkWidget *top = gtk_menu_item_new_with_mnemonic(menus[m].title);
        GtkWidget *sub = gtk_menu_new();
        for (const VItem *it = menus[m].items; it->label; it++) {
            GtkWidget *mi;
            if (!strcmp(it->label, "-")) {
                mi = gtk_separator_menu_item_new();
            } else {
                mi = gtk_menu_item_new_with_mnemonic(it->label);
                if (it->key)
                    gtk_accel_label_set_accel(GTK_ACCEL_LABEL(gtk_bin_get_child(GTK_BIN(mi))), it->key, it->mods);
                g_object_set_data(G_OBJECT(mi), "viewer", v);
                g_signal_connect(mi, "activate", G_CALLBACK(on_menu_item), (gpointer)it);
            }
            gtk_menu_shell_append(GTK_MENU_SHELL(sub), mi);
        }
        gtk_menu_item_set_submenu(GTK_MENU_ITEM(top), sub);
        gtk_menu_shell_append(shell, top);
    }
}

/* ---------- drawing ---------- */

static void draw_box(cairo_t *cr, GtkWidget *w, const char *text, double x, double y, gboolean right)
{
    PangoLayout *l = gtk_widget_create_pango_layout(w, text);
    int tw, th;
    pango_layout_get_pixel_size(l, &tw, &th);
    if (right)
        x -= tw + 16;
    cairo_set_source_rgba(cr, 0, 0, 0, 0.65);
    cairo_rectangle(cr, x, y, tw + 16, th + 12);
    cairo_fill(cr);
    cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_move_to(cr, x + 8, y + 6);
    pango_cairo_show_layout(cr, l);
    g_object_unref(l);
}

static void draw_histogram(cairo_t *cr, Viewer *v, double x, double y)
{
    cairo_set_source_rgba(cr, 0, 0, 0, 0.65);
    cairo_rectangle(cr, x, y, 266, 110);
    cairo_fill(cr);
    guint mx = 1;
    for (int c = 0; c < 3; c++)
        for (int i = 1; i < 255; i++)
            mx = MAX(mx, v->hist[c][i]);
    cairo_set_operator(cr, CAIRO_OPERATOR_ADD);
    for (int c = 0; c < 3; c++) {
        cairo_set_source_rgba(cr, c == 0 ? 0.8 : 0, c == 1 ? 0.8 : 0, c == 2 ? 0.8 : 0, 0.8);
        cairo_move_to(cr, x + 5, y + 105);
        for (int i = 0; i < 256; i++)
            cairo_line_to(cr, x + 5 + i, y + 105 - MIN(1.0, v->hist[c][i] / (double)mx) * 100);
        cairo_line_to(cr, x + 5 + 255, y + 105);
        cairo_close_path(cr);
        cairo_fill(cr);
    }
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
}

/* Downscaling a large photo with a good filter is the slow part of a redraw:
 * do it once per image and zoom level and reuse the result. */
static cairo_surface_t *display_surface(Viewer *v, double s)
{
    if (s >= 1.0 || !v->surf)
        return NULL;
    if (v->disp && fabs(v->disp_scale - s) < 1e-9)
        return v->disp;
    clear_disp(v);
    int iw = gdk_pixbuf_get_width(v->img), ih = gdk_pixbuf_get_height(v->img);
    int dw = MAX(1, (int)ceil(iw * s)), dh = MAX(1, (int)ceil(ih * s));
    v->disp = cairo_image_surface_create(cairo_image_surface_get_format(v->surf), dw, dh);
    cairo_t *cr = cairo_create(v->disp);
    cairo_scale(cr, s, s);
    cairo_set_source_surface(cr, v->surf, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_paint(cr);
    cairo_destroy(cr);
    v->disp_scale = s;
    return v->disp;
}

static gboolean on_draw(GtkWidget *w, cairo_t *cr, Viewer *v)
{
    int aw = gtk_widget_get_allocated_width(w), ah = gtk_widget_get_allocated_height(w);
    if (v->fullscreen)
        cairo_set_source_rgb(cr, 0, 0, 0);
    else
        cairo_set_source_rgb(cr, 0.16, 0.16, 0.17);
    cairo_paint(cr);

    if (v->video) {   /* the still, fitted and dimmed a little under the Play button */
        if (v->vstill) {
            int sw = cairo_image_surface_get_width(v->vstill), sh = cairo_image_surface_get_height(v->vstill);
            double k = MIN((double)aw / sw, (double)ah / sh);
            cairo_save(cr);
            cairo_translate(cr, floor((aw - sw * k) / 2), floor((ah - sh * k) / 2));
            cairo_scale(cr, k, k);
            cairo_set_source_surface(cr, v->vstill, 0, 0);
            cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
            cairo_paint_with_alpha(cr, 0.75);
            cairo_restore(cr);
        } else {
            draw_play_sign(cr, aw / 2.0, ah / 2.0 - 110, 48);
        }
        return TRUE;
    }
    if (!v->img) {
        char *t = g_strdup_printf("Cannot open the image\n%s", v->err ? v->err : "");
        draw_box(cr, w, t, 20, 20, FALSE);
        g_free(t);
        return TRUE;
    }

    double s = view_scale(v), ox, oy;
    origin(v, &ox, &oy);
    int iw = gdk_pixbuf_get_width(v->img), ih = gdk_pixbuf_get_height(v->img);
    cairo_filter_t filter = s >= 3 ? CAIRO_FILTER_NEAREST : CAIRO_FILTER_GOOD;

    cairo_save(cr);
    if (v->psurf) {
        /* the preview may have a different size (e.g. border): keep it centered */
        int pw = gdk_pixbuf_get_width(v->preview), ph = gdk_pixbuf_get_height(v->preview);
        double k = s / v->pscale;
        cairo_translate(cr, floor(ox + iw * s / 2 - pw * k / 2), floor(oy + ih * s / 2 - ph * k / 2));
        cairo_scale(cr, k, k);
        cairo_set_source_surface(cr, v->psurf, 0, 0);
        cairo_pattern_set_filter(cairo_get_source(cr), filter);
        cairo_rectangle(cr, 0, 0, pw, ph);
    } else {
        cairo_surface_t *disp = display_surface(v, s);
        if (disp) {
            cairo_set_source_surface(cr, disp, ox, oy);
            cairo_rectangle(cr, ox, oy, cairo_image_surface_get_width(disp), cairo_image_surface_get_height(disp));
        } else {
            cairo_translate(cr, ox, oy);
            cairo_scale(cr, s, s);
            cairo_set_source_surface(cr, v->surf, 0, 0);
            cairo_pattern_set_filter(cairo_get_source(cr), filter);
            cairo_rectangle(cr, 0, 0, iw, ih);
        }
    }
    cairo_fill(cr);
    cairo_restore(cr);

    int x, y, sw, sh;
    if (!v->psurf && sel_rect(v, &x, &y, &sw, &sh)) {
        double rx = ox + x * s, ry = oy + y * s, rw = sw * s, rh = sh * s;
        cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
        cairo_rectangle(cr, 0, 0, aw, ah);
        cairo_rectangle(cr, rx, ry, rw, rh);
        cairo_set_source_rgba(cr, 0, 0, 0, 0.45);
        cairo_fill(cr);
        cairo_set_line_width(cr, 1);
        cairo_rectangle(cr, floor(rx) + 0.5, floor(ry) + 0.5, floor(rw), floor(rh));
        cairo_set_source_rgb(cr, 0, 0, 0);
        cairo_stroke_preserve(cr);
        double dash[] = {4, 4};
        cairo_set_dash(cr, dash, 2, 0);
        cairo_set_source_rgb(cr, 1, 1, 1);
        cairo_stroke(cr);
        cairo_set_dash(cr, NULL, 0, 0);
        char *t = g_strdup_printf("%d × %d", sw, sh);
        draw_box(cr, w, t, rx, MAX(0, ry - 30), FALSE);
        g_free(t);
    }

    if (v->show_info) {
        char *base = g_filename_display_basename(cur_path(v));
        char *size = g_format_size(v->fsize);
        char *t = g_strdup_printf("%s\n%d / %u\n%d × %d px (%.1f MP)   %s\nZoom %.0f%%%s%s%s%s", base, v->index + 1,
                                  v->files->len, iw, ih, iw * (double)ih / 1e6, size, s * 100,
                                  v->profile ? "\nColor profile: " : "", v->profile ? v->profile : "",
                                  v->exif ? "\n\n" : "", v->exif ? v->exif : "");
        draw_box(cr, w, t, 10, 10, FALSE);
        draw_histogram(cr, v, aw - 276, ah - 120);
        g_free(t);
        g_free(size);
        g_free(base);
    }
    return TRUE;
}

/* ---------- input ---------- */

static void set_cursor(Viewer *v, const char *name)
{
    GdkWindow *gw = gtk_widget_get_window(v->area);
    GdkCursor *c = name ? gdk_cursor_new_from_name(gdk_window_get_display(gw), name) : NULL;
    gdk_window_set_cursor(gw, c);
    if (c)
        g_object_unref(c);
}

/* Shows the image at 100% with the clicked point kept under the pointer;
 * dragging then pans, and peek_end() restores the previous view. */
static void peek_begin(Viewer *v, double x, double y)
{
    int aw = gtk_widget_get_allocated_width(v->area), ah = gtk_widget_get_allocated_height(v->area);
    double ix, iy;
    to_image(v, x, y, &ix, &iy);
    v->peek_fit = v->fit;
    v->peek_zoom = v->zoom;
    v->peek_cx = v->cx;
    v->peek_cy = v->cy;
    v->peeking = TRUE;
    v->fit = FALSE;
    int bw, bh, iw = gdk_pixbuf_get_width(v->img), ih = gdk_pixbuf_get_height(v->img);
    area_box(v, &bw, &bh);
    if (iw < bw && ih < bh) {
        /* smaller than the window: 100% would change nothing, so enlarge it to fill instead */
        v->zoom = MIN((double)bw / iw, (double)bh / ih);
        v->cx = iw / 2.0;
        v->cy = ih / 2.0;
    } else {
        v->zoom = 1.0;
        v->cx = ix - (x - aw / 2.0);
        v->cy = iy - (y - ah / 2.0);
    }
    double ox, oy;
    origin(v, &ox, &oy);   /* clamps the center, so pan from where the view really is */
    v->panning = TRUE;
    v->px = x, v->py = y, v->pcx = v->cx, v->pcy = v->cy;
    set_cursor(v, "grabbing");
    update_ui(v);
}

static void peek_end(Viewer *v)
{
    v->peeking = FALSE;
    v->fit = v->peek_fit;
    v->zoom = v->peek_zoom;
    v->cx = v->peek_cx;
    v->cy = v->peek_cy;
    set_cursor(v, NULL);
}

static gboolean on_press(GtkWidget *w, GdkEventButton *e, Viewer *v)
{
    gtk_widget_grab_focus(w);
    if (e->button == 3) {
        gtk_menu_popup_at_pointer(GTK_MENU(v->popup), (GdkEvent *)e);
        return TRUE;
    }
    if (!v->img)
        return TRUE;
    if (e->type == GDK_2BUTTON_PRESS && e->button == 1) {
        if (v->peeking)
            peek_end(v);
        v->panning = v->selecting = FALSE;
        v->has_sel = FALSE;
        act_fullscreen(v);
        return TRUE;
    }
    if (e->type != GDK_BUTTON_PRESS)
        return TRUE;
    if (e->button == 1 && !(e->state & (GDK_SHIFT_MASK | GDK_CONTROL_MASK))) {
        peek_begin(v, e->x, e->y);
    } else if (e->button == 2) {
        if (v->fit) {
            v->zoom = view_scale(v);
            v->fit = FALSE;
        }
        v->panning = TRUE;
        v->px = e->x, v->py = e->y, v->pcx = v->cx, v->pcy = v->cy;
    } else if (e->button == 1) {
        v->selecting = TRUE;
        v->has_sel = FALSE;
        to_image(v, e->x, e->y, &v->sx0, &v->sy0);
        v->sx1 = v->sx0, v->sy1 = v->sy0;
    }
    return TRUE;
}

static gboolean on_motion(GtkWidget *w, GdkEventMotion *e, Viewer *v)
{
    if (v->panning) {
        double s = view_scale(v);
        v->cx = v->pcx - (e->x - v->px) / s;
        v->cy = v->pcy - (e->y - v->py) / s;
        gtk_widget_queue_draw(w);
    } else if (v->selecting) {
        double ix, iy;
        to_image(v, e->x, e->y, &ix, &iy);
        double dx = ix - v->sx0, dy = iy - v->sy0;
        if (v->ratio > 0) {
            if (fabs(dx) >= fabs(dy))
                dy = copysign(fabs(dx) / v->ratio, dy == 0 ? 1 : dy);
            else
                dx = copysign(fabs(dy) / v->ratio, dx == 0 ? 1 : dx);
        }
        v->sx1 = CLAMP(v->sx0 + dx, 0, gdk_pixbuf_get_width(v->img));
        v->sy1 = CLAMP(v->sy0 + dy, 0, gdk_pixbuf_get_height(v->img));
        v->has_sel = TRUE;
        update_ui(v);
    }
    return TRUE;
}

static gboolean on_release(GtkWidget *w, GdkEventButton *e, Viewer *v)
{
    if (v->selecting) {
        double s = view_scale(v);
        if (fabs(v->sx1 - v->sx0) * s < 4 && fabs(v->sy1 - v->sy0) * s < 4)
            v->has_sel = FALSE;
    }
    if (v->peeking && e->button == 1)
        peek_end(v);
    v->panning = v->selecting = FALSE;
    update_ui(v);
    return TRUE;
}

static gboolean on_scroll(GtkWidget *w, GdkEventScroll *e, Viewer *v)
{
    gboolean up = e->direction == GDK_SCROLL_UP;
    if (e->direction != GDK_SCROLL_UP && e->direction != GDK_SCROLL_DOWN)
        return FALSE;
    if (e->state & GDK_CONTROL_MASK)
        zoom_at(v, up ? 1.25 : 0.8, e->x, e->y);
    else if (up)
        act_prev(v);
    else
        act_next(v);
    return TRUE;
}

static void act_escape(Viewer *v)
{
    if (v->has_sel) {
        v->has_sel = FALSE;
        update_ui(v);
    } else if (v->slide_id) {
        slideshow_stop(v);
    } else {
        act_close(v);
    }
}

static gboolean on_key(GtkWidget *w, GdkEventKey *e, Viewer *v)
{
    if (!browser_viewer_mode(v->b))
        return FALSE;   /* browser mode: the keys belong to the browser */
    if (!gtk_widget_get_sensitive(gtk_bin_get_child(GTK_BIN(v->win))))
        return TRUE;
    GdkModifierType mods = e->state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK | GDK_MOD1_MASK);
    switch (e->keyval) {
    case GDK_KEY_Right: case GDK_KEY_Page_Down: case GDK_KEY_space: case GDK_KEY_KP_Page_Down:
        act_next(v);
        return TRUE;
    case GDK_KEY_Left: case GDK_KEY_Page_Up: case GDK_KEY_BackSpace: case GDK_KEY_KP_Page_Up:
        act_prev(v);
        return TRUE;
    case GDK_KEY_plus: case GDK_KEY_equal: case GDK_KEY_KP_Add:
        act_zoom_in(v);
        return TRUE;
    case GDK_KEY_minus: case GDK_KEY_KP_Subtract:
        act_zoom_out(v);
        return TRUE;
    case GDK_KEY_Return: case GDK_KEY_KP_Enter: case GDK_KEY_F11:
        act_fullscreen(v);
        return TRUE;
    case GDK_KEY_Escape:
        act_escape(v);
        return TRUE;
    case GDK_KEY_Up: case GDK_KEY_Down:
        if (v->img && !v->fit) {
            v->cy += (e->keyval == GDK_KEY_Up ? -60 : 60) / view_scale(v);
            gtk_widget_queue_draw(v->area);
        }
        return TRUE;
    }
    guint key = gdk_keyval_to_lower(e->keyval);
    for (gsize m = 0; m <= G_N_ELEMENTS(menus); m++)   /* the menus, then m_keys */
        for (const VItem *it = m < G_N_ELEMENTS(menus) ? menus[m].items : m_keys; it->label; it++)
            if (it->fn && it->key && it->key == key && it->mods == mods) {
                it->fn(v);
                return TRUE;
            }
    return FALSE;
}

static Viewer *viewer_of(Browser *b);

/* Opens a board on the image shown in the viewer (the browser's Tools menu). */
void viewer_tool(Browser *b, int tool)
{
    static const VFn fns[] = {
        [TOOL_CROP] = act_crop_board, [TOOL_ROTATE] = act_rotate_free, [TOOL_RETOUCH] = act_draw,
        [TOOL_LAB] = act_lab, [TOOL_COLOR] = act_color_board, [TOOL_MEASURE] = act_measure,
        [TOOL_QR] = act_qr,
    };
    Viewer *v = viewer_of(b);
    if (v && browser_viewer_mode(b) && tool >= 0 && tool < (int)G_N_ELEMENTS(fns))
        fns[tool](v);
}

static gboolean on_state(GtkWidget *w, GdkEventWindowState *e, Viewer *v)
{
    v->fullscreen = (e->new_window_state & GDK_WINDOW_STATE_FULLSCREEN) != 0;
    gtk_widget_set_visible(v->menubar, !v->fullscreen);
    gtk_widget_set_visible(v->bar, !v->fullscreen);
    gtk_widget_queue_draw(v->area);
    return FALSE;
}

static Viewer *viewer_of(Browser *b)
{
    GtkWidget *page = browser_viewer_page(b);
    return page ? g_object_get_data(G_OBJECT(page), "viewer") : NULL;
}

gboolean viewer_confirm_close(Browser *b)
{
    Viewer *v = viewer_of(b);
    if (!v)
        return TRUE;
    slideshow_stop(v);
    if (v->modified && !browser_viewer_mode(b))
        viewer_resume(b);   /* show what would be lost */
    return confirm_discard(v);
}

void viewer_resume(Browser *b)
{
    Viewer *v = viewer_of(b);
    if (!v)
        return;
    browser_set_mode(b, TRUE, NULL);
    update_ui(v);
    gtk_widget_grab_focus(v->area);
}

static void on_destroy(GtkWidget *w, Viewer *v)
{
    clear_video(v);
    g_signal_handler_disconnect(v->win, v->key_id);
    g_signal_handler_disconnect(v->win, v->state_id);
    slideshow_stop(v);
    clear_history(v);
    set_preview(v, NULL, 1.0);
    g_clear_object(&v->img);
    g_clear_object(&v->clean);
    if (v->surf)
        cairo_surface_destroy(v->surf);
    clear_disp(v);
    cache_close(v->cache);
    gtk_widget_destroy(v->popup);
    g_ptr_array_unref(v->files);
    g_free(v->exif);
    g_free(v->profile);
    g_free(v->err);
    g_free(v);
}

static void on_size(GtkWidget *w, GdkRectangle *a, Viewer *v)
{
    update_ui(v);
}

static GtkWidget *bar_button(const char *icon, const char *tip, GCallback fn, Viewer *v)
{
    GtkWidget *bt = gtk_button_new_from_icon_name(icon, GTK_ICON_SIZE_BUTTON);
    gtk_button_set_relief(GTK_BUTTON(bt), GTK_RELIEF_NONE);
    gtk_widget_set_tooltip_text(bt, tip);
    gtk_widget_set_focus_on_click(bt, FALSE);
    g_signal_connect_swapped(bt, "clicked", fn, v);
    return bt;
}

void viewer_open(Browser *b, GPtrArray *files, int index, gboolean fullscreen, gboolean slideshow)
{
    Viewer *v = viewer_of(b);
    if (v) {   /* one viewer per window: load the new list into it */
        browser_set_mode(b, TRUE, NULL);
        slideshow_stop(v);
        if (!confirm_discard(v)) {
            g_ptr_array_unref(files);
            update_ui(v);
            return;
        }
        g_ptr_array_unref(v->files);
        v->files = files;
        v->index = CLAMP(index, 0, (int)files->len - 1);
        v->dir = 1;
        v->fit = TRUE;
        v->has_sel = FALSE;
        gtk_widget_grab_focus(v->area);
        viewer_load(v);
        if (fullscreen || slideshow)
            gtk_window_fullscreen(vwin(v));
        if (slideshow)
            act_slideshow(v);
        return;
    }

    v = g_new0(Viewer, 1);
    v->b = b;
    v->files = files;
    v->index = CLAMP(index, 0, (int)files->len - 1);
    v->dir = 1;
    v->fit = TRUE;
    v->zoom = 1.0;
    v->cache = cache_new();
    v->win = GTK_WIDGET(browser_window(b));

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    v->page = box;
    g_object_set_data(G_OBJECT(box), "viewer", v);
    v->menubar = gtk_menu_bar_new();
    build_menus(v, GTK_MENU_SHELL(v->menubar));
    v->area = gtk_drawing_area_new();
    gtk_widget_set_can_focus(v->area, TRUE);
    gtk_widget_add_events(v->area, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK |
                                       GDK_POINTER_MOTION_MASK | GDK_SCROLL_MASK);
    v->status = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(v->status), 0);
    gtk_label_set_ellipsize(GTK_LABEL(v->status), PANGO_ELLIPSIZE_END);
    gtk_widget_set_margin_start(v->status, 8);
    v->bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_box_pack_start(GTK_BOX(v->bar), v->status, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(v->bar), bar_button("view-grid", "Back to the browser (Esc)", G_CALLBACK(act_close), v),
                     FALSE, FALSE, 2);
    gtk_box_pack_start(GTK_BOX(box), v->menubar, FALSE, FALSE, 0);
    GtkWidget *overlay = gtk_overlay_new();
    gtk_container_add(GTK_CONTAINER(overlay), v->area);
    v->play_btn = gtk_button_new();
    GtkWidget *pl = gtk_label_new(NULL);
    gtk_label_set_markup(GTK_LABEL(pl), "<span size=\"x-large\" weight=\"bold\">▶   Play video</span>");
    gtk_container_add(GTK_CONTAINER(v->play_btn), pl);
    gtk_widget_show(pl);   /* the button is kept out of show_all, and its label with it */
    gtk_widget_set_tooltip_text(v->play_btn, "Open the video in the system's video player (P)");
    gtk_style_context_add_class(gtk_widget_get_style_context(v->play_btn), "suggested-action");
    gtk_widget_set_halign(v->play_btn, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(v->play_btn, GTK_ALIGN_CENTER);
    gtk_widget_set_focus_on_click(v->play_btn, FALSE);
    g_signal_connect_swapped(v->play_btn, "clicked", G_CALLBACK(act_play), v);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), v->play_btn);
    gtk_widget_set_no_show_all(v->play_btn, TRUE);
    gtk_box_pack_start(GTK_BOX(box), overlay, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(box), v->bar, FALSE, FALSE, 0);

    v->popup = gtk_menu_new();
    build_menus(v, GTK_MENU_SHELL(v->popup));
    gtk_menu_attach_to_widget(GTK_MENU(v->popup), v->area, NULL);
    gtk_widget_show_all(v->popup);

    g_signal_connect(v->area, "draw", G_CALLBACK(on_draw), v);
    g_signal_connect(v->area, "button-press-event", G_CALLBACK(on_press), v);
    g_signal_connect(v->area, "button-release-event", G_CALLBACK(on_release), v);
    g_signal_connect(v->area, "motion-notify-event", G_CALLBACK(on_motion), v);
    g_signal_connect(v->area, "scroll-event", G_CALLBACK(on_scroll), v);
    g_signal_connect(v->area, "size-allocate", G_CALLBACK(on_size), v);
    v->key_id = g_signal_connect(v->win, "key-press-event", G_CALLBACK(on_key), v);
    v->state_id = g_signal_connect(v->win, "window-state-event", G_CALLBACK(on_state), v);
    g_signal_connect(box, "destroy", G_CALLBACK(on_destroy), v);

    gtk_widget_show_all(box);
    browser_attach_viewer(b, box);
    browser_set_mode(b, TRUE, NULL);
    gtk_widget_grab_focus(v->area);
    viewer_load(v);
    if (fullscreen || slideshow)
        gtk_window_fullscreen(vwin(v));
    if (slideshow)
        act_slideshow(v);
}
