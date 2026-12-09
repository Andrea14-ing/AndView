/* browser.c - main window: folder tree, thumbnail grid, preview and file operations */
#include "common.h"
#include <errno.h>
#include <string.h>
#include <glib/gstdio.h>

enum { COL_PIXBUF, COL_NAME, COL_PATH, COL_ISDIR, COL_MTIME, COL_SIZE, N_COLS };
enum { T_NAME, T_PATH, T_N };
enum { SORT_NAME, SORT_DATE, SORT_SIZE, SORT_TYPE };

struct Browser {
    GtkWidget *win, *tree, *icons, *entry, *status, *preview, *pinfo, *sort_combo, *desc_btn, *size_scale;
    GtkWidget *popup;
    GtkCellRenderer *name_cell;
    GtkTreeStore *tstore;
    GtkListStore *store;
    char *dir, *preview_path;
    gint gen;                   /* bumped on every reload; stale thumbnail jobs are dropped */
    GThreadPool *pool, *ppool;  /* thumbnails, preview */
    GdkPixbuf *folder_icon, *blank, *video_icon;
    GtkWidget *play_btn;        /* under the preview, for a selected video */
    guint resize_id;
    char *pending;              /* a path sent by a second launch, waiting for a dialog to close */
    guint pending_id;
    /* one window, two modes: the browser page and the viewer page of a stack */
    GtkWidget *stack, *bpage, *vpage;
    GtkToolItem *viewer_btn;
    GtkAccelGroup *ag;
    gboolean ag_on;
    char *title;
};

typedef struct {
    Browser *b;
    gint gen;
    char *path;
    GtkTreeRowReference *ref;
    int size, w, h;
    gboolean preview;
    GdkPixbuf *result;
    char *exif;
} ThumbJob;

static void load_dir(Browser *b, const char *dir);

static GtkWindow *bwin(Browser *b)
{
    return GTK_WINDOW(b->win);
}

/* ---------- browser and viewer modes ---------- */

GtkWindow *browser_window(Browser *b)
{
    return bwin(b);
}

GtkWidget *browser_viewer_page(Browser *b)
{
    return b->vpage;
}

gboolean browser_viewer_mode(Browser *b)
{
    return b->vpage && gtk_stack_get_visible_child(GTK_STACK(b->stack)) == b->vpage;
}

/* Selects path in the grid and scrolls to it. */
static void select_path(Browser *b, const char *path)
{
    GtkTreeModel *m = GTK_TREE_MODEL(b->store);
    GtkTreeIter it;
    for (gboolean ok = gtk_tree_model_get_iter_first(m, &it); ok; ok = gtk_tree_model_iter_next(m, &it)) {
        char *p;
        gtk_tree_model_get(m, &it, COL_PATH, &p, -1);
        gboolean hit = path_same(p, path);
        g_free(p);
        if (hit) {
            GtkTreePath *tp = gtk_tree_model_get_path(m, &it);
            gtk_icon_view_unselect_all(GTK_ICON_VIEW(b->icons));
            gtk_icon_view_select_path(GTK_ICON_VIEW(b->icons), tp);
            gtk_icon_view_set_cursor(GTK_ICON_VIEW(b->icons), tp, NULL, FALSE);
            gtk_icon_view_scroll_to_path(GTK_ICON_VIEW(b->icons), tp, TRUE, 0.5, 0.5);
            gtk_tree_path_free(tp);
            return;
        }
    }
}

/* Shows the viewer page or the browser page. The browser's shortcuts are switched off in
 * viewer mode so keys such as Ctrl+B mean what the viewer says. Going back to the
 * browser selects the image that was being viewed. */
void browser_set_mode(Browser *b, gboolean viewer, const char *select)
{
    if (viewer && !b->vpage)
        return;
    gtk_stack_set_visible_child(GTK_STACK(b->stack), viewer ? b->vpage : b->bpage);
    if (viewer == b->ag_on) {
        if (viewer)
            gtk_window_remove_accel_group(bwin(b), b->ag);
        else
            gtk_window_add_accel_group(bwin(b), b->ag);
        b->ag_on = !viewer;
    }
    if (!viewer) {
        gtk_window_unfullscreen(bwin(b));
        if (b->title)
            gtk_window_set_title(bwin(b), b->title);
        if (select)
            select_path(b, select);
        gtk_widget_grab_focus(b->icons);
    }
}

static void on_vpage_destroy(GtkWidget *w, Browser *b)
{
    gboolean shown = browser_viewer_mode(b);
    b->vpage = NULL;
    if (gtk_widget_in_destruction(b->win))   /* closing: the browser page and its buttons are already gone */
        return;
    gtk_widget_set_sensitive(GTK_WIDGET(b->viewer_btn), FALSE);
    if (shown)
        browser_set_mode(b, FALSE, NULL);
}

void browser_attach_viewer(Browser *b, GtkWidget *page)
{
    b->vpage = page;
    gtk_stack_add_named(GTK_STACK(b->stack), page, "viewer");
    g_signal_connect(page, "destroy", G_CALLBACK(on_vpage_destroy), b);
    gtk_widget_set_sensitive(GTK_WIDGET(b->viewer_btn), TRUE);
}

static void act_back_to_viewer(Browser *b)
{
    if (b->vpage)
        viewer_resume(b);
}

/* ---------- thumbnails ---------- */

/* Centers pb on a transparent square so all grid cells line up. */
static GdkPixbuf *pad_square(GdkPixbuf *pb, int size)
{
    GdkPixbuf *a = gdk_pixbuf_add_alpha(pb, FALSE, 0, 0, 0);
    GdkPixbuf *sq = gdk_pixbuf_new(GDK_COLORSPACE_RGB, TRUE, 8, size, size);
    gdk_pixbuf_fill(sq, 0);
    int w = MIN(size, gdk_pixbuf_get_width(a)), h = MIN(size, gdk_pixbuf_get_height(a));
    gdk_pixbuf_copy_area(a, 0, 0, w, h, sq, (size - w) / 2, (size - h) / 2);
    g_object_unref(a);
    return sq;
}

static void set_preview_info(Browser *b, ThumbJob *j)
{
    GStatBuf st;
    char *base = g_filename_display_basename(j->path);
    GString *s = g_string_new(base);
    if (is_video_file(j->path))
        g_string_append(s, "\nVideo");
    else if (j->w > 0)
        g_string_append_printf(s, "\n%d × %d px (%.1f MP)", j->w, j->h, j->w * (double)j->h / 1e6);
    if (g_stat(j->path, &st) == 0) {
        char *size = g_format_size(st.st_size);
        GDateTime *dt = g_date_time_new_from_unix_local(st.st_mtime);
        char *date = g_date_time_format(dt, "%Y-%m-%d %H:%M");
        g_string_append_printf(s, "\n%s\n%s", size, date);
        g_free(date);
        g_date_time_unref(dt);
        g_free(size);
    }
    if (j->exif)
        g_string_append_printf(s, "\n\n%s", j->exif);
    gtk_label_set_text(GTK_LABEL(b->pinfo), s->str);
    g_string_free(s, TRUE);
    g_free(base);
}

static gboolean thumb_done(gpointer data)
{
    ThumbJob *j = data;
    Browser *b = j->b;
    if (j->preview) {
        if (b->preview_path && !strcmp(b->preview_path, j->path)) {
            gtk_image_set_from_pixbuf(GTK_IMAGE(b->preview), j->result);
            set_preview_info(b, j);
            gtk_widget_set_visible(b->play_btn, is_video_file(j->path));
        }
    } else if (j->result && j->gen == b->gen && gtk_tree_row_reference_valid(j->ref)) {
        GtkTreePath *p = gtk_tree_row_reference_get_path(j->ref);
        GtkTreeIter it;
        if (gtk_tree_model_get_iter(GTK_TREE_MODEL(b->store), &it, p))
            gtk_list_store_set(b->store, &it, COL_PIXBUF, j->result, -1);
        gtk_tree_path_free(p);
    }
    g_clear_object(&j->result);
    if (j->ref)
        gtk_tree_row_reference_free(j->ref);
    g_free(j->exif);
    g_free(j->path);
    g_free(j);
    return G_SOURCE_REMOVE;
}

/* Runs in a worker thread: only gdk-pixbuf and libexif calls, no GTK. */
static void thumb_worker(gpointer data, gpointer user)
{
    ThumbJob *j = data;
    if ((j->preview || g_atomic_int_get(&j->b->gen) == j->gen) && is_video_file(j->path)) {
        GdkPixbuf *still = video_thumbnail(j->path, j->size);
        if (still) {
            GdkPixbuf *badge = add_play_badge(still);
            j->result = j->preview ? g_object_ref(badge) : pad_square(badge, j->size);
            g_object_unref(badge);
            g_object_unref(still);
        } else {
            j->result = g_object_ref(j->b->video_icon);
        }
    } else if (j->preview || g_atomic_int_get(&j->b->gen) == j->gen) {
        GdkPixbuf *pb = gdk_pixbuf_new_from_file_at_scale(j->path, j->size, j->size, TRUE, NULL);
        if (pb) {
            color_manage(pb, j->path);
            GdkPixbuf *r = gdk_pixbuf_apply_embedded_orientation(pb);
            g_object_unref(pb);
            j->result = j->preview ? r : pad_square(r, j->size);
            if (!j->preview)
                g_object_unref(r);
        }
        if (j->preview) {
            gdk_pixbuf_get_file_info(j->path, &j->w, &j->h);
            j->exif = exif_summary(j->path);
        }
    }
    g_idle_add(thumb_done, j);
}

static void queue_thumb(Browser *b, GtkTreeIter *it)
{
    ThumbJob *j = g_new0(ThumbJob, 1);
    GtkTreePath *p = gtk_tree_model_get_path(GTK_TREE_MODEL(b->store), it);
    j->b = b;
    j->gen = b->gen;
    j->size = settings.thumb_size;
    j->ref = gtk_tree_row_reference_new(GTK_TREE_MODEL(b->store), p);
    gtk_tree_model_get(GTK_TREE_MODEL(b->store), it, COL_PATH, &j->path, -1);
    gtk_tree_path_free(p);
    g_thread_pool_push(b->pool, j, NULL);
}

static void make_icons(Browser *b)
{
    int s = settings.thumb_size;
    g_clear_object(&b->blank);
    g_clear_object(&b->folder_icon);
    b->blank = gdk_pixbuf_new(GDK_COLORSPACE_RGB, TRUE, 8, s, s);
    gdk_pixbuf_fill(b->blank, 0x80808020);
    GdkPixbuf *f = gtk_icon_theme_load_icon(gtk_icon_theme_get_default(), "folder", s * 3 / 4,
                                            GTK_ICON_LOOKUP_FORCE_SIZE, NULL);
    b->folder_icon = f ? pad_square(f, s) : g_object_ref(b->blank);
    if (f)
        g_object_unref(f);
    /* for videos without a still: the theme's video icon with the play sign */
    g_clear_object(&b->video_icon);
    GdkPixbuf *v = gtk_icon_theme_load_icon(gtk_icon_theme_get_default(), "video-x-generic", s * 3 / 4,
                                            GTK_ICON_LOOKUP_FORCE_SIZE, NULL);
    GdkPixbuf *vs = v ? pad_square(v, s) : g_object_ref(b->blank);
    b->video_icon = add_play_badge(vs);
    g_object_unref(vs);
    if (v)
        g_object_unref(v);
}

/* ---------- list model ---------- */

static gint sort_func(GtkTreeModel *m, GtkTreeIter *a, GtkTreeIter *b, gpointer data)
{
    int mode = GPOINTER_TO_INT(data);
    gboolean da, db;
    char *na, *nb;
    gint64 ta, tb, sa, sb;
    gtk_tree_model_get(m, a, COL_ISDIR, &da, COL_NAME, &na, COL_MTIME, &ta, COL_SIZE, &sa, -1);
    gtk_tree_model_get(m, b, COL_ISDIR, &db, COL_NAME, &nb, COL_MTIME, &tb, COL_SIZE, &sb, -1);
    GtkSortType order;
    gtk_tree_sortable_get_sort_column_id(GTK_TREE_SORTABLE(m), NULL, &order);
    int r = 0;
    if (da != db) {
        /* folders always come first, whatever the order */
        r = da ? -1 : 1;
        if (order == GTK_SORT_DESCENDING)
            r = -r;
    } else {
        if (mode == SORT_DATE)
            r = (ta > tb) - (ta < tb);
        else if (mode == SORT_SIZE)
            r = (sa > sb) - (sa < sb);
        else if (mode == SORT_TYPE) {
            const char *ea = strrchr(na, '.'), *eb = strrchr(nb, '.');
            r = g_ascii_strcasecmp(ea ? ea : "", eb ? eb : "");
        }
        if (r == 0)
            r = name_order(na, nb);
    }
    g_free(na);
    g_free(nb);
    return r;
}

static void apply_sort(Browser *b)
{
    int mode = gtk_combo_box_get_active(GTK_COMBO_BOX(b->sort_combo));
    gboolean desc = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(b->desc_btn));
    gtk_tree_sortable_set_sort_column_id(GTK_TREE_SORTABLE(b->store), MAX(mode, 0),
                                         desc ? GTK_SORT_DESCENDING : GTK_SORT_ASCENDING);
}

static void load_dir(Browser *b, const char *dir)
{
    GError *e = NULL;
    GDir *d = g_dir_open(dir, 0, &e);
    if (!d) {
        gtk_label_set_text(GTK_LABEL(b->status), e->message);
        g_error_free(e);
        return;
    }
    char *ndir = g_strdup(dir);
    g_free(b->dir);
    b->dir = ndir;
    g_free(settings.last_dir);
    settings.last_dir = g_strdup(ndir);
    char *disp = g_filename_display_name(ndir);
    gtk_entry_set_text(GTK_ENTRY(b->entry), disp);
    g_free(b->title);
    b->title = g_strdup_printf("%s – %s", disp, APP_NAME);
    if (!browser_viewer_mode(b))
        gtk_window_set_title(bwin(b), b->title);
    g_free(disp);

    g_atomic_int_inc(&b->gen);
    GtkTreeModel *m = GTK_TREE_MODEL(b->store);
    g_object_ref(m);
    gtk_icon_view_set_model(GTK_ICON_VIEW(b->icons), NULL);
    gtk_list_store_clear(b->store);
    gtk_tree_sortable_set_sort_column_id(GTK_TREE_SORTABLE(m), GTK_TREE_SORTABLE_UNSORTED_SORT_COLUMN_ID,
                                         GTK_SORT_ASCENDING);
    int nimg = 0, nvid = 0, ndirs = 0;
    gint64 total = 0;
    const char *name;
    while ((name = g_dir_read_name(d))) {
        char *full = g_build_filename(ndir, name, NULL);
        GStatBuf st;
        if (!file_hidden(full) && g_stat(full, &st) == 0) {
            gboolean isdir = S_ISDIR(st.st_mode);
            gboolean video = !isdir && is_video_file(name);
            if (isdir || video || is_image_file(name)) {
                char *dn = g_filename_display_name(name);
                gtk_list_store_insert_with_values(b->store, NULL, -1, COL_PIXBUF, isdir ? b->folder_icon : b->blank,
                                                  COL_NAME, dn, COL_PATH, full, COL_ISDIR, isdir,
                                                  COL_MTIME, (gint64)st.st_mtime, COL_SIZE, (gint64)st.st_size, -1);
                g_free(dn);
                if (isdir) {
                    ndirs++;
                } else {
                    *(video ? &nvid : &nimg) += 1;
                    total += st.st_size;
                }
            }
        }
        g_free(full);
    }
    g_dir_close(d);
    apply_sort(b);
    gtk_icon_view_set_model(GTK_ICON_VIEW(b->icons), m);
    g_object_unref(m);

    GtkTreeIter it;
    gboolean ok = gtk_tree_model_get_iter_first(m, &it);
    for (; ok; ok = gtk_tree_model_iter_next(m, &it)) {
        gboolean isdir;
        gtk_tree_model_get(m, &it, COL_ISDIR, &isdir, -1);
        if (!isdir)
            queue_thumb(b, &it);
    }

    char *size = g_format_size(total);
    char *s = nvid ? g_strdup_printf("%d images, %d videos (%s), %d folders", nimg, nvid, size, ndirs)
                   : g_strdup_printf("%d images (%s), %d folders", nimg, size, ndirs);
    gtk_label_set_text(GTK_LABEL(b->status), s);
    g_free(s);
    g_free(size);
    g_clear_pointer(&b->preview_path, g_free);
    gtk_image_clear(GTK_IMAGE(b->preview));
    gtk_label_set_text(GTK_LABEL(b->pinfo), "");
    gtk_widget_hide(b->play_btn);
}

void browser_reload(Browser *b)
{
    if (b && b->dir)
        load_dir(b, b->dir);
}

void browser_refresh_file(Browser *b, const char *path)
{
    if (!b)
        return;
    GtkTreeModel *m = GTK_TREE_MODEL(b->store);
    GtkTreeIter it;
    gboolean ok = gtk_tree_model_get_iter_first(m, &it);
    for (; ok; ok = gtk_tree_model_iter_next(m, &it)) {
        char *p;
        gtk_tree_model_get(m, &it, COL_PATH, &p, -1);
        gboolean same = path_same(p, path);
        g_free(p);
        if (same) {
            GStatBuf st;
            if (g_stat(path, &st) == 0)
                gtk_list_store_set(b->store, &it, COL_MTIME, (gint64)st.st_mtime, COL_SIZE, (gint64)st.st_size, -1);
            queue_thumb(b, &it);
            return;
        }
    }
    /* not in the current folder listing: a new file was saved here */
    char *dir = g_path_get_dirname(path);
    if (path_same(dir, b->dir))
        load_dir(b, b->dir);
    g_free(dir);
}

/* ---------- selection helpers ---------- */

static GPtrArray *image_list(Browser *b, const char *sel, int *idx)
{
    GPtrArray *a = g_ptr_array_new_with_free_func(g_free);
    GtkTreeModel *m = GTK_TREE_MODEL(b->store);
    GtkTreeIter it;
    gboolean ok = gtk_tree_model_get_iter_first(m, &it);
    *idx = 0;
    for (; ok; ok = gtk_tree_model_iter_next(m, &it)) {
        gboolean isdir;
        char *p;
        gtk_tree_model_get(m, &it, COL_ISDIR, &isdir, COL_PATH, &p, -1);
        if (isdir) {
            g_free(p);
            continue;
        }
        if (sel && path_same(p, sel))
            *idx = a->len;
        g_ptr_array_add(a, p);
    }
    return a;
}

/* Selected entries in display order; folders only when with_dirs. */
static GPtrArray *selected(Browser *b, gboolean with_dirs)
{
    GPtrArray *a = g_ptr_array_new_with_free_func(g_free);
    GList *l = gtk_icon_view_get_selected_items(GTK_ICON_VIEW(b->icons));
    l = g_list_sort(l, (GCompareFunc)gtk_tree_path_compare);
    for (GList *i = l; i; i = i->next) {
        GtkTreeIter it;
        if (!gtk_tree_model_get_iter(GTK_TREE_MODEL(b->store), &it, i->data))
            continue;
        gboolean isdir;
        char *p;
        gtk_tree_model_get(GTK_TREE_MODEL(b->store), &it, COL_ISDIR, &isdir, COL_PATH, &p, -1);
        if (!isdir || with_dirs)
            g_ptr_array_add(a, p);
        else
            g_free(p);
    }
    g_list_free_full(l, (GDestroyNotify)gtk_tree_path_free);
    return a;
}

/* Removes videos, for the operations that only work on images. */
static GPtrArray *images_only(GPtrArray *a)
{
    for (guint i = a->len; i-- > 0;)
        if (is_video_file(g_ptr_array_index(a, i)))
            g_ptr_array_remove_index(a, i);
    return a;
}

static void open_viewer_at(Browser *b, const char *path, gboolean fs, gboolean slide)
{
    int idx = 0;
    GPtrArray *a = image_list(b, path, &idx);
    if (!a->len) {
        g_ptr_array_unref(a);
        gtk_label_set_text(GTK_LABEL(b->status), "No images in this folder");
        return;
    }
    viewer_open(b, a, idx, fs, slide);
}

void browser_open_file(Browser *b, const char *path)
{
    open_viewer_at(b, path, FALSE, FALSE);
}

/* A modal window (a board, a dialog run with gtk_dialog_run) is open over the main window. */
static GtkWindow *modal_window(void)
{
    GList *l = gtk_window_list_toplevels();
    GtkWindow *m = NULL;
    for (GList *i = l; i && !m; i = i->next)
        if (gtk_widget_get_visible(i->data) && gtk_window_get_modal(i->data))
            m = i->data;
    g_list_free(l);
    return m;
}

static gboolean open_pending(gpointer data)
{
    Browser *b = data;
    if (modal_window())
        return G_SOURCE_CONTINUE;   /* the board or dialog keeps its image until it closes */
    b->pending_id = 0;
    char *p = b->pending;
    b->pending = NULL;
    if (g_file_test(p, G_FILE_TEST_IS_DIR)) {
        load_dir(b, p);
        browser_set_mode(b, FALSE, NULL);   /* an image being edited stays in the viewer (Esc) */
    } else {
        char *dir = g_path_get_dirname(p);
        if (!path_same(dir, b->dir))
            load_dir(b, dir);
        g_free(dir);
        open_viewer_at(b, p, FALSE, FALSE);
    }
    g_free(p);
    return G_SOURCE_REMOVE;
}

/* A second launch of the program passes its file or folder here and quits: it opens in this
 * window, which comes to the front. Over an open board or dialog it waits for it to close. */
void browser_open_external(Browser *b, const char *path)
{
    GtkWindow *m = modal_window();
    gtk_window_deiconify(bwin(b));
    gtk_window_present(m ? m : bwin(b));
    if (!path)
        return;
    if (!g_file_test(path, G_FILE_TEST_EXISTS)) {
        char *msg = g_strdup_printf("File or folder not found: %s", path);
        gtk_label_set_text(GTK_LABEL(b->status), msg);
        g_free(msg);
        return;
    }
    g_free(b->pending);
    b->pending = g_strdup(path);
    if (!b->pending_id)
        b->pending_id = g_timeout_add(m ? 400 : 50, open_pending, b);
}

static void open_selected(Browser *b, gboolean fs, gboolean slide)
{
    GPtrArray *s = selected(b, FALSE);
    open_viewer_at(b, s->len ? g_ptr_array_index(s, 0) : NULL, fs, slide);
    g_ptr_array_unref(s);
}

/* ---------- actions ---------- */

static void act_open_folder(Browser *b)
{
    GtkWidget *d = gtk_file_chooser_dialog_new("Open Folder", bwin(b), GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER,
                                               "_Cancel", GTK_RESPONSE_CANCEL, "_Open", GTK_RESPONSE_ACCEPT, NULL);
    if (b->dir)
        gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(d), b->dir);
    if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) {
        char *p = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));
        if (p)
            load_dir(b, p);
        g_free(p);
    }
    gtk_widget_destroy(d);
}

static void act_up(Browser *b)
{
    if (!b->dir)
        return;
    char *p = g_path_get_dirname(b->dir);
    if (strcmp(p, b->dir))
        load_dir(b, p);
    g_free(p);
}

static void act_home(Browser *b) { load_dir(b, g_get_home_dir()); }
static void act_refresh(Browser *b) { browser_reload(b); }
static void act_view(Browser *b) { open_selected(b, FALSE, FALSE); }
static void act_view_fs(Browser *b) { open_selected(b, TRUE, FALSE); }
static void act_slideshow(Browser *b) { open_selected(b, TRUE, TRUE); }
static void act_select_all(Browser *b) { gtk_icon_view_select_all(GTK_ICON_VIEW(b->icons)); }
static void act_quit(Browser *b)
{
    if (!b->vpage || viewer_confirm_close(b))
        gtk_widget_destroy(b->win);
}

static void act_metadata(Browser *b)
{
    GPtrArray *s = selected(b, FALSE);
    if (s->len)
        metadata_window(bwin(b), g_ptr_array_index(s, 0));
    else
        msg(bwin(b), GTK_MESSAGE_INFO, "Select an image first.");
    g_ptr_array_unref(s);
}

static void act_strip(Browser *b)
{
    GPtrArray *s = images_only(selected(b, FALSE));
    if (s->len && confirm(bwin(b), "Remove EXIF, GPS, XMP, IPTC and comments from %u files?\n\n"
                                   "Only JPEG files are changed, without recompressing them. "
                                   "Their orientation flag is removed too.", s->len)) {
        int ok = 0, fail = 0;
        for (guint i = 0; i < s->len; i++) {
            if (meta_strip(g_ptr_array_index(s, i), NULL))
                ok++;
            else
                fail++;
        }
        browser_reload(b);
        msg(bwin(b), GTK_MESSAGE_INFO, "Metadata removed from %d files; %d skipped (not JPEG or unreadable).",
            ok, fail);
    }
    g_ptr_array_unref(s);
}

static void act_compare(Browser *b)
{
    GPtrArray *s = images_only(selected(b, FALSE));
    if (s->len < 2 || s->len > 4)
        msg(bwin(b), GTK_MESSAGE_INFO, "Select 2 to 4 images to compare (Ctrl+click).");
    else
        compare_open(bwin(b), s);
    g_ptr_array_unref(s);
}

/* Batch operations work on the selection only, never silently on the whole folder. */
static GPtrArray *batch_files(Browser *b, const char *what)
{
    GPtrArray *s = selected(b, FALSE);
    if (!s->len) {
        msg(bwin(b), GTK_MESSAGE_INFO, "Select the images to %s first.\n"
            "Ctrl+click or Shift+click to pick several, Ctrl+A to select all.", what);
        g_ptr_array_unref(s);
        return NULL;
    }
    return s;
}

GPtrArray *browser_selected(Browser *b)
{
    return selected(b, FALSE);
}

static void act_batch_convert(Browser *b)
{
    GPtrArray *s = batch_files(b, "convert");
    if (s) {
        batch_convert_dialog(bwin(b), s, b);
        g_ptr_array_unref(s);
    }
}

static void act_batch_rename(Browser *b)
{
    GPtrArray *s = batch_files(b, "rename");
    if (s) {
        batch_rename_dialog(bwin(b), s, b);
        g_ptr_array_unref(s);
    }
}

static void act_delete(Browser *b)
{
    GPtrArray *s = selected(b, FALSE);
    if (s->len && confirm(bwin(b), "Move %u files to the Recycle Bin?", s->len)) {
        int fail = 0, allow = -1;
        for (guint i = 0; i < s->len && allow != 0; i++)
            if (!trash_file(bwin(b), g_ptr_array_index(s, i), &allow, NULL) && allow != 0)
                fail++;
        browser_reload(b);
        if (fail)
            msg(bwin(b), GTK_MESSAGE_WARNING, "%d files could not be deleted.", fail);
    }
    g_ptr_array_unref(s);
}

static void act_rename(Browser *b)
{
    GPtrArray *s = selected(b, TRUE);
    if (s->len != 1) {
        if (s->len > 1)
            act_batch_rename(b);
        g_ptr_array_unref(s);
        return;
    }
    const char *path = g_ptr_array_index(s, 0);
    char *base = g_path_get_basename(path), *dir = g_path_get_dirname(path);
    GtkWidget *d = gtk_dialog_new_with_buttons("Rename", bwin(b), GTK_DIALOG_MODAL,
                                               "_Cancel", GTK_RESPONSE_CANCEL, "_Rename", GTK_RESPONSE_OK, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
    GtkWidget *e = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(e), base);
    gtk_entry_set_activates_default(GTK_ENTRY(e), TRUE);
    gtk_entry_set_width_chars(GTK_ENTRY(e), 40);
    gtk_container_set_border_width(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(d))), 12);
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(d))), e, TRUE, TRUE, 0);
    gtk_widget_show_all(d);
    const char *dot = strrchr(base, '.');
    gtk_editable_select_region(GTK_EDITABLE(e), 0, dot ? (int)g_utf8_pointer_to_offset(base, dot) : -1);
    if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK) {
        const char *nn = gtk_entry_get_text(GTK_ENTRY(e));
        char *np = g_build_filename(dir, nn, NULL);
        if (*nn && strcmp(nn, base)) {
            if (!file_name_valid(nn))
                msg(bwin(b), GTK_MESSAGE_ERROR, "A file name cannot contain  \\ / : * ? \" < > |");
            else if (g_file_test(np, G_FILE_TEST_EXISTS) && !path_same(np, path))   /* a change of case is fine */
                msg(bwin(b), GTK_MESSAGE_ERROR, "A file named “%s” already exists.", nn);
            else if (g_rename(path, np) != 0)
                msg(bwin(b), GTK_MESSAGE_ERROR, "Could not rename: %s", g_strerror(errno));
            else
                browser_reload(b);
        }
        g_free(np);
    }
    gtk_widget_destroy(d);
    g_free(base);
    g_free(dir);
    g_ptr_array_unref(s);
}

static void copy_or_move(Browser *b, gboolean move)
{
    GPtrArray *s = selected(b, FALSE);
    if (!s->len) {
        g_ptr_array_unref(s);
        return;
    }
    GtkWidget *d = gtk_file_chooser_dialog_new(move ? "Move To…" : "Copy To…", bwin(b),
                                               GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER, "_Cancel", GTK_RESPONSE_CANCEL,
                                               move ? "_Move" : "_Copy", GTK_RESPONSE_ACCEPT, NULL);
    gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(d), b->dir);
    if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) {
        char *dest = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));
        gtk_widget_hide(d);
        GString *errs = g_string_new(NULL);
        for (guint i = 0; i < s->len; i++) {
            const char *src = g_ptr_array_index(s, i);
            char *base = g_path_get_basename(src), *dp = g_build_filename(dest, base, NULL);
            GFile *fs = g_file_new_for_path(src), *fd = g_file_new_for_path(dp);
            GError *e = NULL;
            gboolean ok = move ? g_file_move(fs, fd, G_FILE_COPY_NONE, NULL, NULL, NULL, &e)
                               : g_file_copy(fs, fd, G_FILE_COPY_NONE, NULL, NULL, NULL, &e);
            if (!ok) {
                g_string_append_printf(errs, "%s: %s\n", base, e->message);
                g_error_free(e);
            }
            g_object_unref(fs);
            g_object_unref(fd);
            g_free(dp);
            g_free(base);
        }
        if (move)
            browser_reload(b);
        if (errs->len)
            msg(bwin(b), GTK_MESSAGE_WARNING, "Some files were not processed:\n%s", errs->str);
        g_string_free(errs, TRUE);
        g_free(dest);
    }
    gtk_widget_destroy(d);
    g_ptr_array_unref(s);
}

static void act_copy_to(Browser *b) { copy_or_move(b, FALSE); }
static void act_move_to(Browser *b) { copy_or_move(b, TRUE); }

static void rotate_files(Browser *b, GdkPixbufRotation r)
{
    GPtrArray *s = images_only(selected(b, FALSE));
    if (s->len && confirm(bwin(b), "Rotate and save %u images?\n"
                                   "JPEG files are recompressed at their own quality; their EXIF data is kept.",
                          s->len)) {
        int fail = 0;
        for (guint i = 0; i < s->len; i++) {
            const char *p = g_ptr_array_index(s, i);
            GdkPixbuf *pb = load_image(p, NULL);
            GdkPixbuf *rot = pb ? gdk_pixbuf_rotate_simple(pb, r) : NULL;
            char *backup = g_strconcat(p, ".avexif", NULL);
            GFile *a = g_file_new_for_path(p), *bk = g_file_new_for_path(backup);
            gboolean have_backup = rot && g_file_copy(a, bk, G_FILE_COPY_OVERWRITE, NULL, NULL, NULL, NULL);
            if (!rot || !save_pixbuf(rot, p, jpeg_quality_for(p), p, NULL)) {
                fail++;
            } else {
                if (have_backup)
                    meta_copy_exif(backup, p, gdk_pixbuf_get_width(rot), gdk_pixbuf_get_height(rot));
                browser_refresh_file(b, p);
            }
            if (have_backup)
                g_unlink(backup);
            g_object_unref(a);
            g_object_unref(bk);
            g_free(backup);
            if (pb)
                g_object_unref(pb);
            if (rot)
                g_object_unref(rot);
            while (gtk_events_pending())
                gtk_main_iteration();
        }
        if (fail)
            msg(bwin(b), GTK_MESSAGE_WARNING, "%d images could not be rotated.", fail);
    }
    g_ptr_array_unref(s);
}

static void act_rot_left(Browser *b) { rotate_files(b, GDK_PIXBUF_ROTATE_COUNTERCLOCKWISE); }
static void act_rot_right(Browser *b) { rotate_files(b, GDK_PIXBUF_ROTATE_CLOCKWISE); }

static void act_settings(Browser *b)
{
    GtkWidget *d = gtk_dialog_new_with_buttons("Settings", bwin(b), GTK_DIALOG_MODAL,
                                               "_Cancel", GTK_RESPONSE_CANCEL, "_OK", GTK_RESPONSE_OK, NULL);
    GtkWidget *g = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(g), 6);
    gtk_grid_set_column_spacing(GTK_GRID(g), 12);
    gtk_container_set_border_width(GTK_CONTAINER(g), 12);
    struct { const char *label; int min, max, *val; GtkWidget *w; } rows[] = {
        {"Slideshow interval (seconds)", 1, 60, &settings.slide_interval, NULL},
        {"JPEG save quality", 1, 100, &settings.jpeg_quality, NULL},
        {"Images preloaded ahead in the viewer", 0, 10, &settings.preload, NULL},
        {"Viewer cache memory limit (MB)", 128, 16384, &settings.cache_mb, NULL},
    };
    for (gsize i = 0; i < G_N_ELEMENTS(rows); i++) {
        GtkWidget *l = gtk_label_new(rows[i].label);
        gtk_widget_set_halign(l, GTK_ALIGN_START);
        rows[i].w = gtk_spin_button_new_with_range(rows[i].min, rows[i].max, 1);
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(rows[i].w), *rows[i].val);
        gtk_grid_attach(GTK_GRID(g), l, 0, i, 1, 1);
        gtk_grid_attach(GTK_GRID(g), rows[i].w, 1, i, 1, 1);
    }
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(d))), g, TRUE, TRUE, 0);
    gtk_widget_show_all(d);
    if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK) {
        for (gsize i = 0; i < G_N_ELEMENTS(rows); i++)
            *rows[i].val = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(rows[i].w));
        settings_save();
    }
    gtk_widget_destroy(d);
}

static void act_help(Browser *b)
{
    msg(bwin(b), GTK_MESSAGE_INFO,
        "Browser\n"
        "  Double-click / Enter: open image or folder\n"
        "  Backspace: parent folder    F5: refresh\n"
        "  F2: rename    Delete: move to the Recycle Bin    Ctrl+A: select all\n"
        "  Ctrl+click, Shift+click: multiple selection\n"
        "  Ctrl+wheel: thumbnail size\n"
        "  F: open full screen    S: slideshow    P: compare (2-4 selected)\n"
        "  Esc: back to the viewer (one window: the viewer and the browser are two modes)\n"
        "  Ctrl+I: metadata    Ctrl+B: batch convert    Ctrl+M: batch rename\n\n"
        "In the viewer press F1 for the editing and retouching commands.");
}

static void act_about(Browser *b) { about_dialog(bwin(b)); }

static void act_play(Browser *b)
{
    GPtrArray *s = selected(b, FALSE);
    guint i;
    for (i = 0; i < s->len && !is_video_file(g_ptr_array_index(s, i)); i++)
        ;
    if (i < s->len)
        play_external(bwin(b), g_ptr_array_index(s, i));
    else
        msg(bwin(b), GTK_MESSAGE_INFO, "Select a video first.");
    g_ptr_array_unref(s);
}

/* ---------- menus ---------- */

typedef void (*BFn)(Browser *b);
typedef struct { const char *label; guint key; GdkModifierType mods; BFn fn; } BItem;

static const BItem m_file[] = {
    {"_Open Folder…", GDK_KEY_o, GDK_CONTROL_MASK, act_open_folder},
    {"_Home Folder", 0, 0, act_home},
    {"_Parent Folder", GDK_KEY_Up, GDK_MOD1_MASK, act_up},
    {"_Refresh", GDK_KEY_F5, 0, act_refresh},
    {"-", 0, 0, NULL},
    {"_Settings…", 0, 0, act_settings},
    {"_Quit", GDK_KEY_q, GDK_CONTROL_MASK, act_quit},
    {NULL, 0, 0, NULL},
};

static const BItem m_edit[] = {
    {"Select _All", GDK_KEY_a, GDK_CONTROL_MASK, act_select_all},
    {"_Rename…", GDK_KEY_F2, 0, act_rename},
    {"Move to Recycle _Bin", 0, 0, act_delete},
    {"-", 0, 0, NULL},
    {"_Copy To…", GDK_KEY_c, GDK_CONTROL_MASK | GDK_SHIFT_MASK, act_copy_to},
    {"_Move To…", GDK_KEY_x, GDK_CONTROL_MASK | GDK_SHIFT_MASK, act_move_to},
    {"-", 0, 0, NULL},
    {"Rotate _Left and Save", 0, 0, act_rot_left},
    {"Rotate R_ight and Save", 0, 0, act_rot_right},
    {NULL, 0, 0, NULL},
};

static const BItem m_view[] = {
    {"_Open in Viewer", 0, 0, act_view},
    {"_Back to Viewer", GDK_KEY_Escape, 0, act_back_to_viewer},
    {"_Play Video Externally", 0, 0, act_play},
    {"Open _Full Screen", 0, 0, act_view_fs},
    {"_Slideshow", 0, 0, act_slideshow},
    {"_Compare Selected", 0, 0, act_compare},
    {"-", 0, 0, NULL},
    {"_Metadata (EXIF, GPS, XMP)…", GDK_KEY_i, GDK_CONTROL_MASK, act_metadata},
    {NULL, 0, 0, NULL},
};

static void act_color_board(Browser *b)
{
    GPtrArray *s = images_only(selected(b, FALSE));
    if (s->len)
        color_board_open(bwin(b), g_ptr_array_index(s, 0), NULL);
    else
        msg(bwin(b), GTK_MESSAGE_INFO, "Select the image to analyze first.");
    g_ptr_array_unref(s);
}

/* The boards edit the image in the viewer: the selected image is opened there first. */
static void open_tool(Browser *b, int tool)
{
    GPtrArray *s = images_only(selected(b, FALSE));
    if (!s->len) {
        msg(bwin(b), GTK_MESSAGE_INFO, "Select an image first.");
    } else {
        open_viewer_at(b, g_ptr_array_index(s, 0), FALSE, FALSE);
        viewer_tool(b, tool);
    }
    g_ptr_array_unref(s);
}

static void act_crop_board(Browser *b) { open_tool(b, TOOL_CROP); }
static void act_rotate_board(Browser *b) { open_tool(b, TOOL_ROTATE); }
static void act_retouch_board(Browser *b) { open_tool(b, TOOL_RETOUCH); }
static void act_lab(Browser *b) { open_tool(b, TOOL_LAB); }
static void act_measure(Browser *b) { open_tool(b, TOOL_MEASURE); }
static void act_qr(Browser *b) { open_tool(b, TOOL_QR); }

/* same entries and order as the viewer's Tools menu */
static const BItem m_tools[] = {
    {"_Crop Board (Crop, Lossless JPEG Save)…", 0, 0, act_crop_board},
    {"R_otate / Straighten Board (Grid, Auto Crop)…", 0, 0, act_rotate_board},
    {"_Retouch Board (Draw, Clone, Heal, Brushes)…", 0, 0, act_retouch_board},
    {"Edit _Lab (Edges, Blur/Sharpen, Channels)…", 0, 0, act_lab},
    {"Color _Analysis Board (RGB, LAB, LCH, XYZ, CIE xy)…", 0, 0, act_color_board},
    {"_Measure Board (Distances from Sensor Size)…", 0, 0, act_measure},
    {"_QR Code Board (Read QR Codes)…", 0, 0, act_qr},
    {"-", 0, 0, NULL},
    {"_Batch Convert / Resize Selected…", GDK_KEY_b, GDK_CONTROL_MASK, act_batch_convert},
    {"Batch Re_name Selected…", GDK_KEY_m, GDK_CONTROL_MASK, act_batch_rename},
    {"Remove Me_tadata from Selected…", 0, 0, act_strip},
    {NULL, 0, 0, NULL},
};

static const BItem m_help[] = {
    {"_Keyboard Shortcuts", GDK_KEY_F1, 0, act_help},
    {"_About", 0, 0, act_about},
    {NULL, 0, 0, NULL},
};

static void on_bmenu(GtkMenuItem *mi, gpointer data)
{
    const BItem *it = data;
    it->fn(g_object_get_data(G_OBJECT(mi), "browser"));
}

static GtkWidget *build_menu(Browser *b, const BItem *items, GtkAccelGroup *ag)
{
    GtkWidget *menu = gtk_menu_new();
    for (const BItem *it = items; it->label; it++) {
        GtkWidget *mi;
        if (!strcmp(it->label, "-")) {
            mi = gtk_separator_menu_item_new();
        } else {
            mi = gtk_menu_item_new_with_mnemonic(it->label);
            if (it->key && ag)
                gtk_widget_add_accelerator(mi, "activate", ag, it->key, it->mods, GTK_ACCEL_VISIBLE);
            g_object_set_data(G_OBJECT(mi), "browser", b);
            g_signal_connect(mi, "activate", G_CALLBACK(on_bmenu), (gpointer)it);
        }
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
    }
    return menu;
}

static GtkWidget *build_menubar(Browser *b, GtkAccelGroup *ag)
{
    static const struct { const char *title; const BItem *items; } top[] = {
        {"_File", m_file}, {"_Edit", m_edit}, {"_View", m_view},
        {"_Tools", m_tools}, {"_Help", m_help},
    };
    GtkWidget *bar = gtk_menu_bar_new();
    for (gsize i = 0; i < G_N_ELEMENTS(top); i++) {
        GtkWidget *mi = gtk_menu_item_new_with_mnemonic(top[i].title);
        gtk_menu_item_set_submenu(GTK_MENU_ITEM(mi), build_menu(b, top[i].items, ag));
        gtk_menu_shell_append(GTK_MENU_SHELL(bar), mi);
    }
    return bar;
}

static void popup_add(Browser *b, GtkWidget *menu, const BItem *items)
{
    GtkWidget *sub = build_menu(b, items, NULL);
    GList *children = gtk_container_get_children(GTK_CONTAINER(sub));
    for (GList *l = children; l; l = l->next) {
        g_object_ref(l->data);
        gtk_container_remove(GTK_CONTAINER(sub), l->data);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), l->data);
        g_object_unref(l->data);
    }
    g_list_free(children);
    gtk_widget_destroy(sub);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
}

/* ---------- signal handlers ---------- */

static void on_item_activated(GtkIconView *iv, GtkTreePath *p, Browser *b)
{
    GtkTreeIter it;
    if (!gtk_tree_model_get_iter(GTK_TREE_MODEL(b->store), &it, p))
        return;
    gboolean isdir;
    char *path;
    gtk_tree_model_get(GTK_TREE_MODEL(b->store), &it, COL_ISDIR, &isdir, COL_PATH, &path, -1);
    if (isdir)
        load_dir(b, path);
    else
        open_viewer_at(b, path, FALSE, FALSE);
    g_free(path);
}

static void on_selection(GtkIconView *iv, Browser *b)
{
    GPtrArray *s = selected(b, FALSE);
    GList *all = gtk_icon_view_get_selected_items(iv);
    guint n = g_list_length(all);
    g_list_free_full(all, (GDestroyNotify)gtk_tree_path_free);
    if (n > 1) {
        char *t = g_strdup_printf("%u items selected", n);
        gtk_label_set_text(GTK_LABEL(b->status), t);
        g_free(t);
    }
    if (s->len && (!b->preview_path || strcmp(b->preview_path, g_ptr_array_index(s, 0)))) {
        g_free(b->preview_path);
        b->preview_path = g_strdup(g_ptr_array_index(s, 0));
        ThumbJob *j = g_new0(ThumbJob, 1);
        j->b = b;
        j->preview = TRUE;
        j->size = 280;
        j->path = g_strdup(b->preview_path);
        g_thread_pool_push(b->ppool, j, NULL);
    }
    g_ptr_array_unref(s);
}

static gboolean on_icons_press(GtkWidget *w, GdkEventButton *e, Browser *b)
{
    if (e->type != GDK_BUTTON_PRESS || e->button != 3)
        return FALSE;
    GtkTreePath *p = gtk_icon_view_get_path_at_pos(GTK_ICON_VIEW(w), e->x, e->y);
    if (p && !gtk_icon_view_path_is_selected(GTK_ICON_VIEW(w), p)) {
        gtk_icon_view_unselect_all(GTK_ICON_VIEW(w));
        gtk_icon_view_select_path(GTK_ICON_VIEW(w), p);
    }
    if (p)
        gtk_tree_path_free(p);
    gtk_menu_popup_at_pointer(GTK_MENU(b->popup), (GdkEvent *)e);
    return TRUE;
}

static gboolean on_icons_key(GtkWidget *w, GdkEventKey *e, Browser *b)
{
    if (e->state & (GDK_CONTROL_MASK | GDK_MOD1_MASK))
        return FALSE;
    switch (e->keyval) {
    case GDK_KEY_Delete: case GDK_KEY_KP_Delete: act_delete(b); return TRUE;
    case GDK_KEY_BackSpace: act_up(b); return TRUE;
    case GDK_KEY_f: case GDK_KEY_F: act_view_fs(b); return TRUE;
    case GDK_KEY_s: case GDK_KEY_S: act_slideshow(b); return TRUE;
    case GDK_KEY_p: case GDK_KEY_P: act_compare(b); return TRUE;
    case GDK_KEY_Escape: act_back_to_viewer(b); return TRUE;
    }
    return FALSE;
}

/* The renderer GtkIconView makes for a text column is far wider than the
 * thumbnail, so names get their own renderer wrapped to the thumbnail width. */
static void set_name_width(Browser *b)
{
    g_object_set(b->name_cell, "wrap-width", settings.thumb_size, NULL);
    gtk_cell_renderer_set_fixed_size(b->name_cell, settings.thumb_size, -1);
    gtk_icon_view_set_item_width(GTK_ICON_VIEW(b->icons), settings.thumb_size);
}

static gboolean resize_thumbs(gpointer data)
{
    Browser *b = data;
    b->resize_id = 0;
    settings.thumb_size = (int)gtk_range_get_value(GTK_RANGE(b->size_scale));
    set_name_width(b);
    make_icons(b);
    browser_reload(b);
    return G_SOURCE_REMOVE;
}

static void on_size_changed(GtkRange *r, Browser *b)
{
    if (b->resize_id)
        g_source_remove(b->resize_id);
    b->resize_id = g_timeout_add(300, resize_thumbs, b);
}

static gboolean on_icons_scroll(GtkWidget *w, GdkEventScroll *e, Browser *b)
{
    if (!(e->state & GDK_CONTROL_MASK))
        return FALSE;
    double v = gtk_range_get_value(GTK_RANGE(b->size_scale));
    if (e->direction == GDK_SCROLL_UP)
        gtk_range_set_value(GTK_RANGE(b->size_scale), v + 16);
    else if (e->direction == GDK_SCROLL_DOWN)
        gtk_range_set_value(GTK_RANGE(b->size_scale), v - 16);
    return TRUE;
}

static void on_sort_changed(GtkWidget *w, Browser *b)
{
    apply_sort(b);
}

static void on_entry_activate(GtkEntry *e, Browser *b)
{
    char *t = g_strstrip(g_strdup(gtk_entry_get_text(e)));
    gsize n = strlen(t);
    if (n > 1 && t[0] == '"' && t[n - 1] == '"') {   /* as copied by Explorer's "Copy as path" */
        t[n - 1] = 0;
        memmove(t, t + 1, n - 1);
    }
    char *p = *t ? path_absolute(t) : NULL;
    g_free(t);
    if (p && g_file_test(p, G_FILE_TEST_IS_DIR))
        load_dir(b, p);
    else if (p && g_file_test(p, G_FILE_TEST_IS_REGULAR)) {
        char *d = g_path_get_dirname(p);
        load_dir(b, d);
        open_viewer_at(b, p, FALSE, FALSE);
        g_free(d);
    }
    g_free(p);
}

/* ---------- folder tree ---------- */

static void tree_add(GtkTreeStore *s, GtkTreeIter *parent, const char *name, const char *path)
{
    GtkTreeIter it, dummy;
    gtk_tree_store_append(s, &it, parent);
    gtk_tree_store_set(s, &it, T_NAME, name, T_PATH, path, -1);
    gtk_tree_store_append(s, &dummy, &it);
    gtk_tree_store_set(s, &dummy, T_NAME, "…", T_PATH, NULL, -1);
}

static gint cmp_names(gconstpointer a, gconstpointer b)
{
    return name_order(*(char *const *)a, *(char *const *)b);
}

/* Subfolders are read lazily the first time a node is expanded. */
static gboolean on_test_expand(GtkTreeView *tv, GtkTreeIter *iter, GtkTreePath *tp, Browser *b)
{
    GtkTreeModel *m = GTK_TREE_MODEL(b->tstore);
    GtkTreeIter child;
    char *cpath = NULL, *path = NULL;
    if (!gtk_tree_model_iter_children(m, &child, iter))
        return FALSE;
    gtk_tree_model_get(m, &child, T_PATH, &cpath, -1);
    if (cpath) {
        g_free(cpath);
        return FALSE;
    }
    gtk_tree_store_remove(b->tstore, &child);
    gtk_tree_model_get(m, iter, T_PATH, &path, -1);
    GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
    GDir *d = g_dir_open(path, 0, NULL);
    if (d) {
        const char *n;
        while ((n = g_dir_read_name(d))) {
            char *full = g_build_filename(path, n, NULL);
            if (g_file_test(full, G_FILE_TEST_IS_DIR) && !file_hidden(full))
                g_ptr_array_add(names, g_strdup(n));
            g_free(full);
        }
        g_dir_close(d);
    }
    g_ptr_array_sort(names, cmp_names);
    for (guint i = 0; i < names->len; i++) {
        char *full = g_build_filename(path, g_ptr_array_index(names, i), NULL);
        char *disp = g_filename_display_name(g_ptr_array_index(names, i));
        tree_add(b->tstore, iter, disp, full);
        g_free(disp);
        g_free(full);
    }
    g_ptr_array_unref(names);
    g_free(path);
    return FALSE;
}

static void on_tree_selection(GtkTreeSelection *sel, Browser *b)
{
    GtkTreeModel *m;
    GtkTreeIter it;
    if (!gtk_tree_selection_get_selected(sel, &m, &it))
        return;
    char *path;
    gtk_tree_model_get(m, &it, T_PATH, &path, -1);
    if (path && !path_same(path, b->dir))
        load_dir(b, path);
    g_free(path);
}

static gboolean tree_has_root(Browser *b, const char *path)
{
    GtkTreeModel *m = GTK_TREE_MODEL(b->tstore);
    GtkTreeIter it;
    gboolean found = FALSE;
    for (gboolean ok = gtk_tree_model_get_iter_first(m, &it); ok && !found; ok = gtk_tree_model_iter_next(m, &it)) {
        char *p;
        gtk_tree_model_get(m, &it, T_PATH, &p, -1);
        found = path_same(p, path);
        g_free(p);
    }
    return found;
}

static void drive_add(const char *name, const char *path, gpointer data)
{
    Browser *b = data;
    if (!tree_has_root(b, path))
        tree_add(b->tstore, NULL, name, path);
}

static void drive_note(const char *name, const char *path, gpointer present)
{
    g_hash_table_add(present, g_strdup(path));
}

/* A memory card or USB stick was connected or removed: the other drives stay as expanded. */
void browser_update_drives(Browser *b)
{
    GHashTable *present = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    drives_foreach(drive_note, present);
    GtkTreeModel *m = GTK_TREE_MODEL(b->tstore);
    GtkTreeIter it;
    for (gboolean ok = gtk_tree_model_get_iter_first(m, &it); ok;) {
        char *p;
        gtk_tree_model_get(m, &it, T_PATH, &p, -1);
        gboolean gone = p && strlen(p) == 3 && p[1] == ':' && !g_hash_table_contains(present, p);
        g_free(p);
        ok = gone ? gtk_tree_store_remove(b->tstore, &it) : gtk_tree_model_iter_next(m, &it);
    }
    g_hash_table_unref(present);
    drives_foreach(drive_add, b);
}

static void build_tree(Browser *b)
{
    b->tstore = gtk_tree_store_new(T_N, G_TYPE_STRING, G_TYPE_STRING);
    tree_add(b->tstore, NULL, "Home", g_get_home_dir());
    const char *special[] = {
        g_get_user_special_dir(G_USER_DIRECTORY_PICTURES),
        g_get_user_special_dir(G_USER_DIRECTORY_DESKTOP),
        g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD),
    };
    for (gsize i = 0; i < G_N_ELEMENTS(special); i++)
        if (special[i] && !path_same(special[i], g_get_home_dir()) && g_file_test(special[i], G_FILE_TEST_IS_DIR)) {
            char *n = g_filename_display_basename(special[i]);
            tree_add(b->tstore, NULL, n, special[i]);
            g_free(n);
        }
    drives_foreach(drive_add, b);

    b->tree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(b->tstore));
    gtk_tree_view_set_headers_visible(GTK_TREE_VIEW(b->tree), FALSE);
    GtkCellRenderer *ri = gtk_cell_renderer_pixbuf_new(), *rt = gtk_cell_renderer_text_new();
    g_object_set(ri, "icon-name", "folder", NULL);
    GtkTreeViewColumn *col = gtk_tree_view_column_new();
    gtk_tree_view_column_pack_start(col, ri, FALSE);
    gtk_tree_view_column_pack_start(col, rt, TRUE);
    gtk_tree_view_column_add_attribute(col, rt, "text", T_NAME);
    gtk_tree_view_append_column(GTK_TREE_VIEW(b->tree), col);
    g_signal_connect(b->tree, "test-expand-row", G_CALLBACK(on_test_expand), b);
    g_signal_connect(gtk_tree_view_get_selection(GTK_TREE_VIEW(b->tree)), "changed",
                     G_CALLBACK(on_tree_selection), b);
}

/* ---------- window ---------- */

static GtkToolItem *tool_button(GtkWidget *tb, const char *icon, const char *tip, BFn fn, Browser *b)
{
    GtkToolItem *t = gtk_tool_button_new(NULL, tip);
    gtk_tool_button_set_icon_name(GTK_TOOL_BUTTON(t), icon);
    gtk_tool_item_set_tooltip_text(t, tip);
    g_signal_connect_swapped(t, "clicked", G_CALLBACK(fn), b);
    gtk_toolbar_insert(GTK_TOOLBAR(tb), t, -1);
    return t;
}

static void tool_widget(GtkWidget *tb, GtkWidget *w)
{
    GtkToolItem *t = gtk_tool_item_new();
    gtk_container_add(GTK_CONTAINER(t), w);
    gtk_toolbar_insert(GTK_TOOLBAR(tb), t, -1);
}

/* Closing the window with an edited image in the viewer asks first. */
static gboolean on_win_delete(GtkWidget *w, GdkEvent *e, Browser *b)
{
    return b->vpage && !viewer_confirm_close(b);
}

static void on_destroy(GtkWidget *w, Browser *b)
{
    settings_save();
    /* thumbnails still being made must not reach the widgets */
    g_atomic_int_inc(&b->gen);
    g_clear_pointer(&b->preview_path, g_free);
    gtk_main_quit();
}

Browser *browser_new(const char *dir)
{
    Browser *b = g_new0(Browser, 1);
    b->pool = g_thread_pool_new(thumb_worker, NULL, MAX(2, (int)g_get_num_processors()), FALSE, NULL);
    b->ppool = g_thread_pool_new(thumb_worker, NULL, 1, FALSE, NULL);
    b->store = gtk_list_store_new(N_COLS, GDK_TYPE_PIXBUF, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_BOOLEAN,
                                  G_TYPE_INT64, G_TYPE_INT64);
    for (int m = SORT_NAME; m <= SORT_TYPE; m++)
        gtk_tree_sortable_set_sort_func(GTK_TREE_SORTABLE(b->store), m, sort_func, GINT_TO_POINTER(m), NULL);
    make_icons(b);

    b->win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_default_size(GTK_WINDOW(b->win), 1280, 820);   /* size after un-maximizing */
    gtk_window_maximize(GTK_WINDOW(b->win));
    GtkAccelGroup *ag = gtk_accel_group_new();
    gtk_window_add_accel_group(GTK_WINDOW(b->win), ag);
    b->ag = ag;
    b->ag_on = TRUE;

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_pack_start(GTK_BOX(vbox), build_menubar(b, ag), FALSE, FALSE, 0);

    GtkWidget *tb = gtk_toolbar_new();
    gtk_toolbar_set_style(GTK_TOOLBAR(tb), GTK_TOOLBAR_ICONS);
    tool_button(tb, "folder-open", "Open folder (Ctrl+O)", act_open_folder, b);
    tool_button(tb, "go-up", "Parent folder (Backspace)", act_up, b);
    tool_button(tb, "go-home", "Home", act_home, b);
    tool_button(tb, "view-refresh", "Refresh (F5)", act_refresh, b);
    gtk_toolbar_insert(GTK_TOOLBAR(tb), gtk_separator_tool_item_new(), -1);
    b->viewer_btn = tool_button(tb, "camera-photo", "Back to the viewer (Esc)", act_back_to_viewer, b);
    gtk_widget_set_sensitive(GTK_WIDGET(b->viewer_btn), FALSE);
    tool_button(tb, "image-x-generic", "Open in viewer (Enter)", act_view, b);
    tool_button(tb, "view-fullscreen", "Full screen (F)", act_view_fs, b);
    tool_button(tb, "media-playback-start", "Slideshow (S)", act_slideshow, b);
    tool_button(tb, "view-dual", "Compare 2-4 images (P)", act_compare, b);
    tool_button(tb, "document-properties", "Metadata: EXIF, GPS, XMP (Ctrl+I)", act_metadata, b);
    gtk_toolbar_insert(GTK_TOOLBAR(tb), gtk_separator_tool_item_new(), -1);
    tool_button(tb, "object-rotate-left", "Rotate left and save", act_rot_left, b);
    tool_button(tb, "object-rotate-right", "Rotate right and save", act_rot_right, b);
    tool_button(tb, "edit-delete", "Move to the Recycle Bin (Delete)", act_delete, b);
    tool_button(tb, "document-save-as", "Batch convert selected images (Ctrl+B)", act_batch_convert, b);
    tool_button(tb, "edit-find-replace", "Batch rename selected images (Ctrl+M)", act_batch_rename, b);
    gtk_toolbar_insert(GTK_TOOLBAR(tb), gtk_separator_tool_item_new(), -1);

    GtkWidget *sbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_box_pack_start(GTK_BOX(sbox), gtk_label_new("Sort:"), FALSE, FALSE, 4);
    b->sort_combo = gtk_combo_box_text_new();
    const char *sorts[] = {"Name", "Date", "Size", "Type"};
    for (gsize i = 0; i < G_N_ELEMENTS(sorts); i++)
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(b->sort_combo), sorts[i]);
    gtk_combo_box_set_active(GTK_COMBO_BOX(b->sort_combo), 0);
    gtk_box_pack_start(GTK_BOX(sbox), b->sort_combo, FALSE, FALSE, 0);
    b->desc_btn = gtk_toggle_button_new();
    gtk_button_set_image(GTK_BUTTON(b->desc_btn), gtk_image_new_from_icon_name("view-sort-descending", GTK_ICON_SIZE_BUTTON));
    gtk_widget_set_tooltip_text(b->desc_btn, "Descending order");
    gtk_box_pack_start(GTK_BOX(sbox), b->desc_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(sbox), gtk_label_new("Thumbnails:"), FALSE, FALSE, 8);
    b->size_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 64, 400, 8);
    gtk_scale_set_draw_value(GTK_SCALE(b->size_scale), FALSE);
    gtk_range_set_value(GTK_RANGE(b->size_scale), settings.thumb_size);
    gtk_widget_set_size_request(b->size_scale, 140, -1);
    gtk_box_pack_start(GTK_BOX(sbox), b->size_scale, FALSE, FALSE, 0);
    tool_widget(tb, sbox);
    gtk_box_pack_start(GTK_BOX(vbox), tb, FALSE, FALSE, 0);

    b->entry = gtk_entry_new();
    gtk_entry_set_icon_from_icon_name(GTK_ENTRY(b->entry), GTK_ENTRY_ICON_PRIMARY, "folder");
    gtk_widget_set_margin_start(b->entry, 4);
    gtk_widget_set_margin_end(b->entry, 4);
    gtk_widget_set_margin_bottom(b->entry, 4);
    gtk_box_pack_start(GTK_BOX(vbox), b->entry, FALSE, FALSE, 0);

    /* left: folder tree above the preview; right: thumbnails */
    build_tree(b);
    GtkWidget *tsw = gtk_scrolled_window_new(NULL, NULL);
    gtk_container_add(GTK_CONTAINER(tsw), b->tree);
    GtkWidget *pbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    b->preview = gtk_image_new();
    gtk_widget_set_size_request(b->preview, 280, 220);
    b->pinfo = gtk_label_new("");
    gtk_label_set_line_wrap(GTK_LABEL(b->pinfo), TRUE);
    gtk_label_set_selectable(GTK_LABEL(b->pinfo), TRUE);
    gtk_label_set_justify(GTK_LABEL(b->pinfo), GTK_JUSTIFY_CENTER);
    gtk_box_pack_start(GTK_BOX(pbox), b->preview, FALSE, FALSE, 6);
    b->play_btn = gtk_button_new_with_mnemonic("▶  _Play Video");
    gtk_widget_set_tooltip_text(b->play_btn, "Open the video in the system's video player");
    gtk_widget_set_halign(b->play_btn, GTK_ALIGN_CENTER);
    g_signal_connect_swapped(b->play_btn, "clicked", G_CALLBACK(act_play), b);
    gtk_box_pack_start(GTK_BOX(pbox), b->play_btn, FALSE, FALSE, 0);   /* right under the still */
    gtk_widget_set_no_show_all(b->play_btn, TRUE);
    gtk_box_pack_start(GTK_BOX(pbox), b->pinfo, FALSE, FALSE, 0);
    GtkWidget *psw = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(psw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(psw), pbox);
    GtkWidget *vpaned = gtk_paned_new(GTK_ORIENTATION_VERTICAL);
    gtk_paned_pack1(GTK_PANED(vpaned), tsw, TRUE, FALSE);
    gtk_paned_pack2(GTK_PANED(vpaned), psw, TRUE, FALSE);
    gtk_paned_set_position(GTK_PANED(vpaned), 360);

    b->icons = gtk_icon_view_new_with_model(GTK_TREE_MODEL(b->store));
    GtkCellRenderer *pix = gtk_cell_renderer_pixbuf_new();
    gtk_cell_layout_pack_start(GTK_CELL_LAYOUT(b->icons), pix, FALSE);
    gtk_cell_layout_add_attribute(GTK_CELL_LAYOUT(b->icons), pix, "pixbuf", COL_PIXBUF);
    b->name_cell = gtk_cell_renderer_text_new();
    g_object_set(b->name_cell, "xalign", 0.5, "alignment", PANGO_ALIGN_CENTER,
                 "wrap-mode", PANGO_WRAP_WORD_CHAR, NULL);
    gtk_cell_layout_pack_start(GTK_CELL_LAYOUT(b->icons), b->name_cell, FALSE);
    gtk_cell_layout_add_attribute(GTK_CELL_LAYOUT(b->icons), b->name_cell, "text", COL_NAME);
    set_name_width(b);
    gtk_icon_view_set_selection_mode(GTK_ICON_VIEW(b->icons), GTK_SELECTION_MULTIPLE);
    gtk_icon_view_set_item_padding(GTK_ICON_VIEW(b->icons), 4);
    gtk_icon_view_set_row_spacing(GTK_ICON_VIEW(b->icons), 6);
    gtk_icon_view_set_column_spacing(GTK_ICON_VIEW(b->icons), 6);
    GtkWidget *isw = gtk_scrolled_window_new(NULL, NULL);
    gtk_container_add(GTK_CONTAINER(isw), b->icons);

    GtkWidget *hpaned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_paned_pack1(GTK_PANED(hpaned), vpaned, FALSE, FALSE);
    gtk_paned_pack2(GTK_PANED(hpaned), isw, TRUE, FALSE);
    gtk_paned_set_position(GTK_PANED(hpaned), 300);
    gtk_box_pack_start(GTK_BOX(vbox), hpaned, TRUE, TRUE, 0);

    b->status = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(b->status), 0);
    gtk_widget_set_margin_start(b->status, 8);
    gtk_widget_set_margin_top(b->status, 3);
    gtk_widget_set_margin_bottom(b->status, 3);
    gtk_box_pack_start(GTK_BOX(vbox), b->status, FALSE, FALSE, 0);
    b->bpage = vbox;
    b->stack = gtk_stack_new();
    gtk_stack_add_named(GTK_STACK(b->stack), vbox, "browser");
    gtk_container_add(GTK_CONTAINER(b->win), b->stack);

    b->popup = gtk_menu_new();
    popup_add(b, b->popup, m_view);
    popup_add(b, b->popup, m_edit);
    popup_add(b, b->popup, m_tools);
    gtk_menu_attach_to_widget(GTK_MENU(b->popup), b->icons, NULL);
    gtk_widget_show_all(b->popup);

    g_signal_connect(b->icons, "item-activated", G_CALLBACK(on_item_activated), b);
    g_signal_connect(b->icons, "selection-changed", G_CALLBACK(on_selection), b);
    g_signal_connect(b->icons, "button-press-event", G_CALLBACK(on_icons_press), b);
    g_signal_connect(b->icons, "key-press-event", G_CALLBACK(on_icons_key), b);
    g_signal_connect(b->icons, "scroll-event", G_CALLBACK(on_icons_scroll), b);
    g_signal_connect(b->size_scale, "value-changed", G_CALLBACK(on_size_changed), b);
    g_signal_connect(b->sort_combo, "changed", G_CALLBACK(on_sort_changed), b);
    g_signal_connect(b->desc_btn, "toggled", G_CALLBACK(on_sort_changed), b);
    g_signal_connect(b->entry, "activate", G_CALLBACK(on_entry_activate), b);
    g_signal_connect(b->win, "delete-event", G_CALLBACK(on_win_delete), b);
    g_signal_connect(b->win, "destroy", G_CALLBACK(on_destroy), b);

    gtk_widget_show_all(b->win);
    gtk_widget_set_sensitive(GTK_WIDGET(b->viewer_btn), FALSE);
    load_dir(b, dir);
    gtk_widget_grab_focus(b->icons);
    return b;
}
