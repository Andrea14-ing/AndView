/* batch.c - batch convert/resize and batch rename, with name patterns built from the
 * date taken (EXIF), a user text, the original name and a counter */
#include "common.h"
#include <errno.h>
#include <string.h>
#include <glib/gstdio.h>

#define PATTERN_HELP \
    "YYYY MM DD hh mm ss = date and time taken (EXIF or video metadata, else the file date)\n" \
    "@ = your text (e.g. the place)    * = original name    ### = counter (001)"

static const struct { const char *name, *pattern; } presets[] = {
    {"Date + text + name (YYYY-MM-DD_hhmmss_@_*)", "YYYY-MM-DD_hhmmss_@_*"},
    {"Date + text (YYYY-MM-DD_hhmmss_@)", "YYYY-MM-DD_hhmmss_@"},
    {"Date + counter (YYYY-MM-DD_###)", "YYYY-MM-DD_###"},
    {"Text + counter (@_###)", "@_###"},
    {"Name + counter (*_###)", "*_###"},
    {"Custom", NULL},
};

/* common sizes, by their long side; short is the standard pairing, used without keep aspect */
static const struct { int lng, shrt; const char *name; } sizes[] = {
    {640, 480, "VGA"}, {800, 600, "SVGA"}, {1024, 768, "XGA"}, {1280, 720, "HD"},
    {1600, 1200, "UXGA"}, {1920, 1080, "Full HD"}, {2048, 1080, "2K"}, {2560, 1440, "QHD"},
    {3840, 2160, "4K UHD"}, {4096, 2160, "DCI 4K"}, {5120, 2880, "5K"}, {7680, 4320, "8K"},
};
#define SIZE_CUSTOM ((int)G_N_ELEMENTS(sizes))

enum { DEST_SAME, DEST_SUB, DEST_OTHER };

/* remembered for the session */
static char *last_pattern, *last_text, *last_sub, *last_other;
static int last_dest = DEST_SAME, last_long = 1920, last_short = 1080;
static gboolean last_keep_aspect = TRUE, last_no_enlarge = TRUE, last_resize;

static gboolean is_sep(char c)
{
    return c == '_' || c == '-' || c == ' ' || c == '.';
}

/* The user text as a safe piece of file name. */
static char *clean_text(const char *t)
{
    char *s = g_strstrip(g_strdup(t ? t : ""));
    clean_file_name(s);
    return s;
}

/* Expands date tokens (YYYY MM DD hh mm ss), '@' (text), '*' (original name) and '#' runs
 * (zero-padded counter). With an empty text the '@' disappears together with one of the
 * separators around it, so "YYYY_@_*" gives "2024_IMG_1234". */
static char *expand_pattern(const char *pattern, const char *base, GDateTime *dt, const char *text, int num)
{
    static const struct { const char *tok, *fmt; } dates[] = {
        {"YYYY", "%Y"}, {"MM", "%m"}, {"DD", "%d"}, {"hh", "%H"}, {"mm", "%M"}, {"ss", "%S"},
    };
    GString *s = g_string_new(NULL);
    for (const char *p = pattern; *p;) {
        gsize i;
        for (i = 0; i < G_N_ELEMENTS(dates); i++)
            if (g_str_has_prefix(p, dates[i].tok))
                break;
        if (i < G_N_ELEMENTS(dates)) {
            char *v = dt ? g_date_time_format(dt, dates[i].fmt) : g_strdup(dates[i].tok);
            g_string_append(s, v);
            g_free(v);
            p += strlen(dates[i].tok);
        } else if (*p == '#') {
            int n = 0;
            while (p[n] == '#')
                n++;
            g_string_append_printf(s, "%0*d", n, num);
            p += n;
        } else if (*p == '*') {
            g_string_append(s, base);
            p++;
        } else if (*p == '@') {
            if (*text)
                g_string_append(s, text);
            else if (is_sep(p[1]) && (!s->len || is_sep(s->str[s->len - 1])))
                p++;   /* drop the separator after the missing text */
            else if (!p[1] && s->len && is_sep(s->str[s->len - 1]))
                g_string_truncate(s, s->len - 1);
            p++;
        } else {
            g_string_append_c(s, *p++);
        }
    }
    char *r = g_string_free(s, FALSE);
    clean_file_name(r);
    return r;
}

static gboolean has_date_token(const char *pattern)
{
    return strstr(pattern, "YYYY") || strstr(pattern, "MM") || strstr(pattern, "DD") || strstr(pattern, "hh") ||
           strstr(pattern, "mm") || strstr(pattern, "ss");
}

/* dir\name[-k]ext */
static char *join_name(const char *dir, const char *name, int k, const char *ext)
{
    char *n = k ? g_strdup_printf("%s-%d%s", name, k, ext) : g_strconcat(name, ext, NULL);
    char *r = g_build_filename(dir, n, NULL);
    g_free(n);
    return r;
}

static char *strip_ext(const char *path)
{
    char *base = g_path_get_basename(path);
    char *dot = strrchr(base, '.');
    if (dot && dot != base)
        *dot = '\0';
    return base;
}

static GtkWidget *row(GtkWidget *grid, int r, const char *label, GtkWidget *w)
{
    GtkWidget *l = gtk_label_new(label);
    gtk_widget_set_halign(l, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(grid), l, 0, r, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), w, 1, r, 1, 1);
    gtk_widget_set_hexpand(w, TRUE);
    return w;
}

static GtkWidget *help_label(void)
{
    GtkWidget *l = gtk_label_new(PATTERN_HELP);
    gtk_widget_set_halign(l, GTK_ALIGN_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(l), "dim-label");
    return l;
}

/* Preset combo that fills the pattern entry; picking "Custom" leaves the entry alone. */
static void on_preset(GtkComboBox *c, GtkEntry *pattern)
{
    int i = gtk_combo_box_get_active(c) - GPOINTER_TO_INT(g_object_get_data(G_OBJECT(c), "offset"));
    if (i < 0)
        gtk_entry_set_text(pattern, "");
    else if (presets[i].pattern)
        gtk_entry_set_text(pattern, presets[i].pattern);
}

static void on_pattern_typed(GtkEditable *e, GtkComboBox *c)
{
    const char *t = gtk_entry_get_text(GTK_ENTRY(e));
    int off = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(c), "offset")), sel = G_N_ELEMENTS(presets) - 1 + off;
    if (off && !*t)
        sel = 0;
    for (gsize i = 0; i < G_N_ELEMENTS(presets); i++)
        if (presets[i].pattern && !strcmp(t, presets[i].pattern))
            sel = i + off;
    g_signal_handlers_block_by_func(c, on_preset, e);
    gtk_combo_box_set_active(c, sel);
    g_signal_handlers_unblock_by_func(c, on_preset, e);
}

static GtkWidget *preset_combo(GtkWidget *pattern, const char *first)
{
    GtkWidget *c = gtk_combo_box_text_new();
    if (first)
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(c), first);
    g_object_set_data(G_OBJECT(c), "offset", GINT_TO_POINTER(first ? 1 : 0));
    for (gsize i = 0; i < G_N_ELEMENTS(presets); i++)
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(c), presets[i].name);
    on_pattern_typed(GTK_EDITABLE(pattern), GTK_COMBO_BOX(c));
    g_signal_connect(c, "changed", G_CALLBACK(on_preset), pattern);
    g_signal_connect(pattern, "changed", G_CALLBACK(on_pattern_typed), c);
    return c;
}

/* ---------- batch convert ---------- */

typedef struct {
    GtkWidget *dlg, *opts, *pattern, *text, *start, *overwrite, *keep_exif, *keep_q;
    GtkWidget *resize, *size, *lng, *shrt, *keep_aspect, *no_enlarge, *size_box;
    GtkWidget *dest[3], *sub, *other, *dest_path;
    char *srcdir;
    gboolean lock;
    GtkWidget *progress, *log;
    GPtrArray *files;
    Browser *b;
    SaveOpts so;
    const SaveFormat *of;
    char *pat, *txt;
    guint idle, pos;
    int ok, fail;
    char *outdir;
} Batch;

static void log_line(Batch *bt, const char *line)
{
    GtkTextBuffer *buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(bt->log));
    GtkTextIter end;
    gtk_text_buffer_get_end_iter(buf, &end);
    gtk_text_buffer_insert(buf, &end, line, -1);
    gtk_text_buffer_insert(buf, &end, "\n", -1);
}

static void set_running(Batch *bt, gboolean running)
{
    gtk_dialog_set_response_sensitive(GTK_DIALOG(bt->dlg), GTK_RESPONSE_OK, !running);
}

/* Output size of a w x h image, FALSE to leave it as it is. The sizes are long and short side,
 * so portrait images get a portrait result; with keep aspect only the long side counts. */
static gboolean target_size(Batch *bt, int w, int h, int *nw, int *nh)
{
    int L = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(bt->lng));
    int S = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(bt->shrt));
    gboolean portrait = h > w;
    if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(bt->keep_aspect))) {
        double s = (double)L / MAX(w, h);
        if (s > 1.0 && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(bt->no_enlarge)))
            return FALSE;
        *nw = MAX(1, (int)(w * s + 0.5));
        *nh = MAX(1, (int)(h * s + 0.5));
    } else {
        *nw = portrait ? S : L;
        *nh = portrait ? L : S;
        if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(bt->no_enlarge)) && *nw >= w && *nh >= h)
            return FALSE;
    }
    return *nw != w || *nh != h;
}

/* The destination chosen in the dialog (new string), NULL if none. */
static char *dest_folder(Batch *bt)
{
    if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(bt->dest[DEST_SAME])))
        return g_strdup(bt->srcdir);
    if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(bt->dest[DEST_OTHER])))
        return gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(bt->other));
    char *sub = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(gtk_bin_get_child(GTK_BIN(bt->sub))))));
    while (*sub == '/' || *sub == '\\')
        memmove(sub, sub + 1, strlen(sub));
    char *r = *sub && !strstr(sub, "..") ? g_build_filename(bt->srcdir, sub, NULL) : NULL;
    g_free(sub);
    return r;
}

/* Converts one file per idle call so the UI stays responsive. */
static gboolean batch_step(gpointer data)
{
    Batch *bt = data;
    if (bt->pos >= bt->files->len) {
        char *t = g_strdup_printf("Done: %d converted, %d errors", bt->ok, bt->fail);
        gtk_progress_bar_set_text(GTK_PROGRESS_BAR(bt->progress), t);
        log_line(bt, t);
        g_free(t);
        bt->idle = 0;
        set_running(bt, FALSE);
        browser_reload(bt->b);
        return G_SOURCE_REMOVE;
    }
    const SaveFormat *of = bt->of;
    const char *src = g_ptr_array_index(bt->files, bt->pos);
    char *base = strip_ext(src);
    GDateTime *dt = *bt->pat && has_date_token(bt->pat) ? meta_date_taken(src, NULL) : NULL;
    char *name = *bt->pat ? expand_pattern(bt->pat, base, dt, bt->txt,
                                           gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(bt->start)) + bt->pos)
                          : g_strdup(base);
    if (dt)
        g_date_time_unref(dt);
    if (!*name) {
        g_free(name);
        name = g_strdup(base);
    }
    char *ext = g_strconcat(".", of->ext, NULL), *dst = join_name(bt->outdir, name, 0, ext);
    if (!gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(bt->overwrite)))
        for (int k = 2; g_file_test(dst, G_FILE_TEST_EXISTS); k++) {
            g_free(dst);
            dst = join_name(bt->outdir, name, k, ext);
        }
    g_free(ext);

    GError *e = NULL;
    GdkPixbuf *pb = load_image(src, &e);
    if (pb && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(bt->resize))) {
        int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb), nw, nh;
        if (target_size(bt, w, h, &nw, &nh)) {
            GdkPixbuf *r = img_resize(pb, nw, nh);
            g_object_unref(pb);
            pb = r;
        }
    }
    char *bname = g_path_get_basename(src);
    SaveOpts so = bt->so;
    if (!strcmp(of->type, "jpeg") && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(bt->keep_q))) {
        int q = jpeg_file_quality(src);   /* 0 for sources that are not JPEG: the slider's value */
        if (q)
            so.quality = q;
    }
    if (pb && save_pixbuf_opts(pb, dst, of->type, &so, src, &e)) {
        if (!strcmp(of->type, "jpeg") && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(bt->keep_exif)) &&
            !path_same(src, dst))
            meta_copy_exif(src, dst, gdk_pixbuf_get_width(pb), gdk_pixbuf_get_height(pb));
        char *dn = g_path_get_basename(dst), *l = g_strdup_printf("%s  →  %s", bname, dn);
        log_line(bt, l);
        g_free(l);
        g_free(dn);
        bt->ok++;
    } else {
        char *l = g_strdup_printf("ERROR %s: %s", bname, e ? e->message : "unknown");
        log_line(bt, l);
        g_free(l);
        bt->fail++;
    }
    g_clear_error(&e);
    if (pb)
        g_object_unref(pb);

    bt->pos++;
    char *t = g_strdup_printf("%u / %u  %s", bt->pos, bt->files->len, bname);
    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(bt->progress), (double)bt->pos / bt->files->len);
    gtk_progress_bar_set_text(GTK_PROGRESS_BAR(bt->progress), t);
    g_free(t);
    g_free(bname);
    g_free(dst);
    g_free(name);
    g_free(base);
    return G_SOURCE_CONTINUE;
}

static void on_batch_response(GtkDialog *d, int resp, Batch *bt)
{
    if (resp == GTK_RESPONSE_OK) {
        if (bt->idle)
            return;
        g_free(bt->outdir);
        bt->outdir = dest_folder(bt);
        if (!bt->outdir) {
            msg(GTK_WINDOW(d), GTK_MESSAGE_ERROR, "Choose a destination folder.");
            return;
        }
        if (g_mkdir_with_parents(bt->outdir, 0755) != 0) {
            msg(GTK_WINDOW(d), GTK_MESSAGE_ERROR, "Cannot create the folder %s: %s", bt->outdir, g_strerror(errno));
            return;
        }
        save_opts_widget_get(bt->opts, &bt->so);
        save_opts_remember(&bt->so);
        settings.batch_keep_quality = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(bt->keep_q));
        settings_save();
        bt->of = save_opts_widget_format(bt->opts);
        g_free(bt->pat);
        g_free(bt->txt);
        bt->pat = g_strdup(gtk_entry_get_text(GTK_ENTRY(bt->pattern)));
        bt->txt = clean_text(gtk_entry_get_text(GTK_ENTRY(bt->text)));
        g_free(last_text);
        last_text = g_strdup(gtk_entry_get_text(GTK_ENTRY(bt->text)));
        bt->pos = 0;
        bt->ok = bt->fail = 0;
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(bt->log)), "", -1);
        set_running(bt, TRUE);
        bt->idle = g_idle_add(batch_step, bt);
        return;
    }
    gtk_widget_destroy(GTK_WIDGET(d));
}

static void on_batch_destroy(GtkWidget *w, Batch *bt)
{
    for (int i = 0; i < 3; i++)
        if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(bt->dest[i])))
            last_dest = i;
    g_free(last_sub);
    last_sub = g_strdup(gtk_entry_get_text(GTK_ENTRY(gtk_bin_get_child(GTK_BIN(bt->sub)))));
    char *o = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(bt->other));
    if (o) {
        g_free(last_other);
        last_other = o;
    }
    last_resize = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(bt->resize));
    last_keep_aspect = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(bt->keep_aspect));
    last_no_enlarge = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(bt->no_enlarge));
    last_long = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(bt->lng));
    last_short = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(bt->shrt));
    g_free(bt->srcdir);
    if (bt->idle)
        g_source_remove(bt->idle);
    g_ptr_array_unref(bt->files);
    g_free(bt->outdir);
    g_free(bt->pat);
    g_free(bt->txt);
    g_free(bt);
}

static void resize_sensitivity(Batch *bt)
{
    gtk_widget_set_sensitive(bt->size_box, gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(bt->resize)));
    gtk_widget_set_sensitive(bt->shrt, !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(bt->keep_aspect)));
}

static void on_resize_toggled(GtkToggleButton *t, Batch *bt)
{
    resize_sensitivity(bt);
}

/* a size from the list fills the fields; typing a size that is not in the list shows Custom */
static void on_size_preset(GtkComboBox *c, Batch *bt)
{
    int i = gtk_combo_box_get_active(c);
    if (bt->lock || i < 0 || i >= SIZE_CUSTOM)
        return;
    bt->lock = TRUE;
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(bt->lng), sizes[i].lng);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(bt->shrt), sizes[i].shrt);
    bt->lock = FALSE;
}

static void match_preset(Batch *bt)
{
    int L = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(bt->lng));
    int S = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(bt->shrt));
    gboolean ka = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(bt->keep_aspect));
    int a = SIZE_CUSTOM;
    for (int i = 0; i < SIZE_CUSTOM; i++)
        if (sizes[i].lng == L && (ka || sizes[i].shrt == S))
            a = i;
    bt->lock = TRUE;
    gtk_combo_box_set_active(GTK_COMBO_BOX(bt->size), a);
    bt->lock = FALSE;
}

static void on_size_typed(GtkSpinButton *sb, Batch *bt)
{
    if (!bt->lock)
        match_preset(bt);
}

static void on_keep_aspect(GtkToggleButton *t, Batch *bt)
{
    resize_sensitivity(bt);
    match_preset(bt);
}

static void on_dest_changed(GtkWidget *w, Batch *bt)
{
    char *d = dest_folder(bt);
    char *disp = d ? g_filename_display_name(d) : NULL;
    gboolean exists = d && g_file_test(d, G_FILE_TEST_IS_DIR);
    char *t = d ? g_markup_printf_escaped("<small>%s%s</small>", disp, exists ? "" : "   (will be created)")
                : g_strdup("<small>Type the name of a subfolder</small>");
    gtk_label_set_markup(GTK_LABEL(bt->dest_path), t);
    g_free(t);
    g_free(disp);
    g_free(d);
}

/* picking a folder with the button selects that choice */
static void on_other_set(GtkFileChooserButton *b, Batch *bt)
{
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(bt->dest[DEST_OTHER]), TRUE);
    on_dest_changed(NULL, bt);
}

/* typing in the subfolder field, or picking from its list, selects that choice */
static void on_sub_typed(GtkEditable *e, Batch *bt)
{
    if (!gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(bt->dest[DEST_SUB])))
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(bt->dest[DEST_SUB]), TRUE);
    on_dest_changed(NULL, bt);
}

static int cmp_names(gconstpointer a, gconstpointer b)
{
    return name_order(*(char *const *)a, *(char *const *)b);
}

/* Existing subfolders of dir (two levels, hidden ones left out), sorted. */
static void add_subfolders(GPtrArray *out, const char *dir, const char *prefix, int depth)
{
    GDir *d = g_dir_open(dir, 0, NULL);
    if (!d)
        return;
    const char *n;
    while ((n = g_dir_read_name(d))) {
        char *full = g_build_filename(dir, n, NULL);
        if (g_file_test(full, G_FILE_TEST_IS_DIR) && !file_hidden(full)) {
            char *rel = prefix ? g_build_filename(prefix, n, NULL) : g_strdup(n);
            g_ptr_array_add(out, rel);
            if (depth > 1)
                add_subfolders(out, full, rel, depth - 1);
        }
        g_free(full);
    }
    g_dir_close(d);
}

/* The destination: same folder, a subfolder of it (existing, or typed and created at
 * start), or any other folder through the file chooser. */
static GtkWidget *dest_widget(Batch *bt)
{
    GtkWidget *g = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(g), 4);
    gtk_grid_set_column_spacing(GTK_GRID(g), 8);
    bt->dest[DEST_SAME] = gtk_radio_button_new_with_mnemonic(NULL, "Sa_me folder as the images");
    bt->dest[DEST_SUB] = gtk_radio_button_new_with_mnemonic_from_widget(GTK_RADIO_BUTTON(bt->dest[0]), "S_ubfolder:");
    bt->dest[DEST_OTHER] = gtk_radio_button_new_with_mnemonic_from_widget(GTK_RADIO_BUTTON(bt->dest[0]), "Ot_her folder:");

    bt->sub = gtk_combo_box_text_new_with_entry();
    GPtrArray *subs = g_ptr_array_new_with_free_func(g_free);
    add_subfolders(subs, bt->srcdir, NULL, 2);
    g_ptr_array_sort(subs, cmp_names);
    for (guint i = 0; i < subs->len; i++)
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(bt->sub), g_ptr_array_index(subs, i));
    g_ptr_array_unref(subs);
    GtkWidget *entry = gtk_bin_get_child(GTK_BIN(bt->sub));
    gtk_entry_set_text(GTK_ENTRY(entry), last_sub && *last_sub ? last_sub : "converted");
    gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "e.g. web or export/small");
    gtk_widget_set_tooltip_text(bt->sub, "Pick an existing subfolder of the images' folder from the list, or type a new name: "
                                         "it is created when the conversion starts");
    gtk_widget_set_hexpand(bt->sub, TRUE);

    bt->other = gtk_file_chooser_button_new("Destination", GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER);
    gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(bt->other), last_other ? last_other : bt->srcdir);
    gtk_file_chooser_set_create_folders(GTK_FILE_CHOOSER(bt->other), TRUE);

    bt->dest_path = gtk_label_new(NULL);
    gtk_label_set_xalign(GTK_LABEL(bt->dest_path), 0);
    gtk_label_set_ellipsize(GTK_LABEL(bt->dest_path), PANGO_ELLIPSIZE_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(bt->dest_path), "dim-label");

    gtk_grid_attach(GTK_GRID(g), bt->dest[DEST_SAME], 0, 0, 2, 1);
    gtk_grid_attach(GTK_GRID(g), bt->dest[DEST_SUB], 0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(g), bt->sub, 1, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(g), bt->dest[DEST_OTHER], 0, 2, 1, 1);
    gtk_grid_attach(GTK_GRID(g), bt->other, 1, 2, 1, 1);
    gtk_grid_attach(GTK_GRID(g), bt->dest_path, 0, 3, 2, 1);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(bt->dest[last_dest]), TRUE);
    for (int i = 0; i < 3; i++)
        g_signal_connect(bt->dest[i], "toggled", G_CALLBACK(on_dest_changed), bt);
    g_signal_connect(entry, "changed", G_CALLBACK(on_sub_typed), bt);
    g_signal_connect(bt->other, "selection-changed", G_CALLBACK(on_dest_changed), bt);
    g_signal_connect(bt->other, "file-set", G_CALLBACK(on_other_set), bt);
    return g;
}

/* Resize: a size from the list or typed, long side first; keep aspect uses the long side only. */
static GtkWidget *resize_widget(Batch *bt)
{
    bt->size_box = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(bt->size_box), 4);
    gtk_grid_set_column_spacing(GTK_GRID(bt->size_box), 8);
    bt->size = gtk_combo_box_text_new();
    for (int i = 0; i < SIZE_CUSTOM; i++) {
        char *t = g_strdup_printf("%d px  –  %s (%d × %d)", sizes[i].lng, sizes[i].name, sizes[i].lng, sizes[i].shrt);
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(bt->size), t);
        g_free(t);
    }
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(bt->size), "Custom");
    bt->lng = gtk_spin_button_new_with_range(16, 30000, 1);
    bt->shrt = gtk_spin_button_new_with_range(16, 30000, 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(bt->lng), last_long);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(bt->shrt), last_short);
    bt->keep_aspect = gtk_check_button_new_with_mnemonic("_Keep aspect ratio (the long side sets the size)");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(bt->keep_aspect), last_keep_aspect);
    gtk_widget_set_tooltip_text(bt->keep_aspect,
        "Off: every image becomes exactly long × short side (portrait images stay portrait), "
        "stretched if its proportions differ");
    bt->no_enlarge = gtk_check_button_new_with_mnemonic("_Do not enlarge smaller images");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(bt->no_enlarge), last_no_enlarge);

    GtkWidget *l = gtk_label_new("Size");
    gtk_widget_set_halign(l, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(bt->size_box), l, 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(bt->size_box), bt->size, 1, 0, 3, 1);
    l = gtk_label_new("Long side");
    gtk_widget_set_halign(l, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(bt->size_box), l, 0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(bt->size_box), bt->lng, 1, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(bt->size_box), gtk_label_new("Short side"), 2, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(bt->size_box), bt->shrt, 3, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(bt->size_box), bt->keep_aspect, 0, 2, 4, 1);
    gtk_grid_attach(GTK_GRID(bt->size_box), bt->no_enlarge, 0, 3, 4, 1);
    gtk_widget_set_margin_start(bt->size_box, 24);
    match_preset(bt);
    g_signal_connect(bt->size, "changed", G_CALLBACK(on_size_preset), bt);
    g_signal_connect(bt->lng, "value-changed", G_CALLBACK(on_size_typed), bt);
    g_signal_connect(bt->shrt, "value-changed", G_CALLBACK(on_size_typed), bt);
    g_signal_connect(bt->keep_aspect, "toggled", G_CALLBACK(on_keep_aspect), bt);
    return bt->size_box;
}

static void on_out_format(GtkWidget *opts, gpointer data)
{
    Batch *bt = data;
    gtk_widget_set_sensitive(bt->keep_exif, !strcmp(save_opts_widget_format(opts)->type, "jpeg"));
    gtk_widget_set_sensitive(bt->keep_q, !strcmp(save_opts_widget_format(opts)->type, "jpeg"));
}

void batch_convert_dialog(GtkWindow *parent, GPtrArray *files, Browser *b)
{
    GPtrArray *imgs = g_ptr_array_new_with_free_func(g_free);   /* videos are not converted */
    for (guint i = 0; i < files->len; i++)
        if (!is_video_file(g_ptr_array_index(files, i)))
            g_ptr_array_add(imgs, g_strdup(g_ptr_array_index(files, i)));
    if (!imgs->len) {
        msg(parent, GTK_MESSAGE_INFO, "Videos cannot be converted. Select some images.");
        g_ptr_array_unref(imgs);
        return;
    }
    files = imgs;
    Batch *bt = g_new0(Batch, 1);
    bt->files = files;   /* takes the reference */
    bt->b = b;
    char *title = g_strdup_printf("Batch Convert – %u image%s", files->len, files->len == 1 ? "" : "s");
    bt->dlg = gtk_dialog_new_with_buttons(title, parent, GTK_DIALOG_DESTROY_WITH_PARENT,
                                          "_Close", GTK_RESPONSE_CLOSE, "_Start", GTK_RESPONSE_OK, NULL);
    g_free(title);
    GtkWidget *g = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(g), 6);
    gtk_grid_set_column_spacing(GTK_GRID(g), 12);
    gtk_container_set_border_width(GTK_CONTAINER(g), 12);
    int r = 0;

    bt->srcdir = g_path_get_dirname(g_ptr_array_index(files, 0));
    GtkWidget *dl = gtk_label_new("Destination");
    gtk_widget_set_halign(dl, GTK_ALIGN_START);
    gtk_widget_set_valign(dl, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(g), dl, 0, r, 1, 1);
    gtk_grid_attach(GTK_GRID(g), dest_widget(bt), 1, r++, 1, 1);

    bt->keep_exif = gtk_check_button_new_with_label("Keep EXIF metadata (JPEG output)");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(bt->keep_exif), TRUE);
    bt->keep_q = gtk_check_button_new_with_label("JPEG images keep their own quality");
    gtk_widget_set_tooltip_text(bt->keep_q, "Each JPEG is saved at the quality it already has; "
                                            "the Quality slider is used for the other images");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(bt->keep_q), settings.batch_keep_quality);
    bt->opts = save_opts_widget("jpeg", G_CALLBACK(on_out_format), bt);
    gtk_grid_attach(GTK_GRID(g), bt->opts, 0, r++, 2, 1);
    gtk_grid_attach(GTK_GRID(g), bt->keep_q, 0, r++, 2, 1);
    gtk_grid_attach(GTK_GRID(g), bt->keep_exif, 0, r++, 2, 1);

    bt->resize = gtk_check_button_new_with_mnemonic("_Resize");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(bt->resize), last_resize);
    gtk_grid_attach(GTK_GRID(g), bt->resize, 0, r++, 2, 1);
    gtk_grid_attach(GTK_GRID(g), resize_widget(bt), 0, r++, 2, 1);

    bt->pattern = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(bt->pattern), "empty = original name");
    gtk_widget_set_tooltip_text(bt->pattern, PATTERN_HELP);
    row(g, r++, "File names", preset_combo(bt->pattern, "Original name"));
    row(g, r++, "Pattern", bt->pattern);
    bt->text = row(g, r++, "Text for @", gtk_entry_new());
    gtk_entry_set_placeholder_text(GTK_ENTRY(bt->text), "optional, e.g. Rome");
    if (last_text)
        gtk_entry_set_text(GTK_ENTRY(bt->text), last_text);
    bt->start = row(g, r++, "Start number", gtk_spin_button_new_with_range(0, 999999, 1));
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(bt->start), 1);
    gtk_grid_attach(GTK_GRID(g), help_label(), 0, r++, 2, 1);
    bt->overwrite = gtk_check_button_new_with_label("Overwrite existing files");
    gtk_grid_attach(GTK_GRID(g), bt->overwrite, 0, r++, 2, 1);

    bt->progress = gtk_progress_bar_new();
    gtk_progress_bar_set_show_text(GTK_PROGRESS_BAR(bt->progress), TRUE);
    gtk_progress_bar_set_text(GTK_PROGRESS_BAR(bt->progress), "Ready");
    gtk_grid_attach(GTK_GRID(g), bt->progress, 0, r++, 2, 1);
    GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
    bt->log = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(bt->log), FALSE);
    gtk_container_add(GTK_CONTAINER(sw), bt->log);
    gtk_widget_set_size_request(sw, 560, 110);
    gtk_grid_attach(GTK_GRID(g), sw, 0, r++, 2, 1);
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(bt->dlg))), g, TRUE, TRUE, 0);

    g_signal_connect(bt->resize, "toggled", G_CALLBACK(on_resize_toggled), bt);
    g_signal_connect(bt->dlg, "response", G_CALLBACK(on_batch_response), bt);
    g_signal_connect(bt->dlg, "destroy", G_CALLBACK(on_batch_destroy), bt);
    resize_sensitivity(bt);
    on_dest_changed(NULL, bt);
    on_out_format(bt->opts, bt);
    gtk_widget_show_all(bt->dlg);
}

/* ---------- batch rename ---------- */

typedef struct {
    GtkWidget *pattern, *text, *start, *summary;
    GtkListStore *store;
    GPtrArray *files, *targets, *dates;
    GArray *exif;    /* gboolean per file: date from EXIF */
} Rename;

/* New full paths for every file. Names already taken (on disk or earlier in the batch) get
 * "-2", "-3"... so nothing is ever overwritten. */
static void compute_targets(Rename *r)
{
    const char *pattern = gtk_entry_get_text(GTK_ENTRY(r->pattern));
    char *text = clean_text(gtk_entry_get_text(GTK_ENTRY(r->text)));
    int start = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(r->start));
    GHashTable *used = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);   /* names in one case */
    g_ptr_array_set_size(r->targets, 0);
    for (guint i = 0; i < r->files->len; i++) {
        const char *src = g_ptr_array_index(r->files, i);
        const char *dot = path_dot(src);
        char *base = strip_ext(src), *dir = g_path_get_dirname(src);
        char *name = expand_pattern(pattern, base, g_ptr_array_index(r->dates, i), text, start + i);
        if (!*name) {
            g_free(name);
            name = g_strdup(base);
        }
        char *full = join_name(dir, name, 0, dot ? dot : ""), *key = g_utf8_casefold(full, -1);
        for (int k = 2; !path_same(full, src) && (g_hash_table_contains(used, key) ||
                                                  g_file_test(full, G_FILE_TEST_EXISTS)); k++) {
            g_free(full);
            g_free(key);
            full = join_name(dir, name, k, dot ? dot : "");
            key = g_utf8_casefold(full, -1);
        }
        g_hash_table_add(used, key);
        g_ptr_array_add(r->targets, full);
        g_free(name);
        g_free(dir);
        g_free(base);
    }
    g_hash_table_destroy(used);
    g_free(text);
}

static void rename_preview(GtkWidget *w, Rename *r)
{
    compute_targets(r);
    gtk_list_store_clear(r->store);
    int nexif = 0;
    for (guint i = 0; i < r->files->len; i++) {
        char *a = g_path_get_basename(g_ptr_array_index(r->files, i));
        char *b = g_path_get_basename(g_ptr_array_index(r->targets, i));
        gboolean ex = g_array_index(r->exif, gboolean, i);
        nexif += ex;
        const char *from = !ex ? "file date" : is_video_file(g_ptr_array_index(r->files, i)) ? "video metadata" : "EXIF";
        gtk_list_store_insert_with_values(r->store, NULL, -1, 0, a, 1, b, 2, from, -1);
        g_free(a);
        g_free(b);
    }
    char *t = g_strdup_printf("%u files, %d with the date taken from their metadata (EXIF or video)",
                              r->files->len, nexif);
    gtk_label_set_text(GTK_LABEL(r->summary), t);
    g_free(t);
}

void batch_rename_dialog(GtkWindow *parent, GPtrArray *files, Browser *b)
{
    Rename r = {.files = files};
    r.targets = g_ptr_array_new_with_free_func(g_free);
    r.dates = g_ptr_array_new_with_free_func((GDestroyNotify)g_date_time_unref);
    r.exif = g_array_new(FALSE, FALSE, sizeof(gboolean));
    for (guint i = 0; i < files->len; i++) {
        gboolean ex;
        g_ptr_array_add(r.dates, meta_date_taken(g_ptr_array_index(files, i), &ex));
        g_array_append_val(r.exif, ex);
    }

    char *title = g_strdup_printf("Batch Rename – %u file%s", files->len, files->len == 1 ? "" : "s");
    GtkWidget *d = gtk_dialog_new_with_buttons(title, parent, GTK_DIALOG_MODAL, "_Cancel", GTK_RESPONSE_CANCEL,
                                               "_Rename", GTK_RESPONSE_OK, NULL);
    g_free(title);
    gtk_window_set_default_size(GTK_WINDOW(d), 720, 520);
    GtkWidget *g = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(g), 6);
    gtk_grid_set_column_spacing(GTK_GRID(g), 12);
    gtk_container_set_border_width(GTK_CONTAINER(g), 12);
    r.pattern = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(r.pattern), last_pattern ? last_pattern : presets[0].pattern);
    gtk_widget_set_tooltip_text(r.pattern, PATTERN_HELP);
    row(g, 0, "Naming", preset_combo(r.pattern, NULL));
    row(g, 1, "Pattern", r.pattern);
    r.text = row(g, 2, "Text for @", gtk_entry_new());
    gtk_entry_set_placeholder_text(GTK_ENTRY(r.text), "optional, e.g. the place: Rome");
    if (last_text)
        gtk_entry_set_text(GTK_ENTRY(r.text), last_text);
    r.start = row(g, 3, "Start number", gtk_spin_button_new_with_range(0, 999999, 1));
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(r.start), 1);
    gtk_grid_attach(GTK_GRID(g), help_label(), 0, 4, 2, 1);

    r.store = gtk_list_store_new(3, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING);
    GtkWidget *tv = gtk_tree_view_new_with_model(GTK_TREE_MODEL(r.store));
    const char *cols[] = {"Current name", "New name", "Date from"};
    for (int i = 0; i < 3; i++) {
        GtkTreeViewColumn *c = gtk_tree_view_column_new_with_attributes(cols[i], gtk_cell_renderer_text_new(),
                                                                        "text", i, NULL);
        gtk_tree_view_column_set_resizable(c, TRUE);
        gtk_tree_view_column_set_expand(c, i < 2);
        gtk_tree_view_append_column(GTK_TREE_VIEW(tv), c);
    }
    GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
    gtk_container_add(GTK_CONTAINER(sw), tv);
    gtk_widget_set_vexpand(sw, TRUE);
    gtk_grid_attach(GTK_GRID(g), sw, 0, 5, 2, 1);
    r.summary = gtk_label_new("");
    gtk_widget_set_halign(r.summary, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(g), r.summary, 0, 6, 2, 1);
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(d))), g, TRUE, TRUE, 0);
    g_signal_connect(r.pattern, "changed", G_CALLBACK(rename_preview), &r);
    g_signal_connect(r.text, "changed", G_CALLBACK(rename_preview), &r);
    g_signal_connect(r.start, "value-changed", G_CALLBACK(rename_preview), &r);
    rename_preview(NULL, &r);
    gtk_widget_show_all(d);

    if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK && *gtk_entry_get_text(GTK_ENTRY(r.pattern))) {
        g_free(last_pattern);
        g_free(last_text);
        last_pattern = g_strdup(gtk_entry_get_text(GTK_ENTRY(r.pattern)));
        last_text = g_strdup(gtk_entry_get_text(GTK_ENTRY(r.text)));
        compute_targets(&r);
        int ok = 0, fail = 0;
        for (guint i = 0; i < files->len; i++) {
            const char *src = g_ptr_array_index(files, i), *dst = g_ptr_array_index(r.targets, i);
            if (!strcmp(src, dst))
                ok++;
            else if ((g_file_test(dst, G_FILE_TEST_EXISTS) && !path_same(src, dst)) || g_rename(src, dst) != 0)
                fail++;
            else {
                ok++;
                g_free(files->pdata[i]);   /* callers see the new names */
                files->pdata[i] = g_strdup(dst);
            }
        }
        browser_reload(b);
        if (fail)
            msg(parent, GTK_MESSAGE_WARNING, "%d files renamed, %d not renamed (name already exists or error).",
                ok, fail);
    }
    gtk_widget_destroy(d);
    g_object_unref(r.store);
    g_ptr_array_unref(r.targets);
    g_ptr_array_unref(r.dates);
    g_array_unref(r.exif);
}
