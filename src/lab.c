/* lab.c - edit lab board: a place to try quick edits on the image (channels, blur / sharpen,
 * edge detection, brightness / contrast) with a live preview. Edits can be kept as steps
 * and stacked; Apply replays every step on the full-size image. */
#include "common.h"
#include <math.h>
#include <string.h>

#define PREVIEW_MAX 1800   /* longest side of the preview image */
#define MAX_STEPS 64

typedef struct {
    int channel;           /* 0 all, 1 R, 2 G, 3 B */
    gboolean gray;
    double blursharp;      /* -100 (blur) .. 100 (sharpen) */
    int edge;              /* EDGE_* */
    double sigma, gain, threshold, mix;
    gboolean invert;
    double bright, contrast;
} Step;

static const Step neutral = {0, FALSE, 0, EDGE_NONE, 1.0, 2.0, 20, 0, FALSE, 0, 0};

typedef struct {
    GtkWidget *win, *area, *status, *steps_lbl, *undo, *gray, *invert;
    GtkWidget *chan[4], *edge[EDGE_COUNT];
    GtkWidget *blursharp, *bright, *contrast, *sigma, *gain, *threshold, *mix;
    GtkWidget *edge_box;
    GdkPixbuf *img, *proxy, *base, *shown;   /* full image, its preview copy, preview after the kept steps, current preview */
    cairo_surface_t *surf, *orig;
    double k;                                /* preview scale */
    Step steps[MAX_STEPS];
    int nsteps;
    gboolean peek, lock;
    guint idle;
    RetouchDone done;
    gpointer data;
} Lab;

static gboolean is_neutral(const Step *s)
{
    return s->channel == 0 && s->blursharp == 0 && s->edge == EDGE_NONE && s->bright == 0 && s->contrast == 0;
}

/* One step on src; k scales the pixel radii (preview < 1, full image 1). New reference. */
static GdkPixbuf *run_step(GdkPixbuf *src, const Step *s, double k)
{
    GdkPixbuf *cur = g_object_ref(src), *t;
#define REPLACE(x) (t = (x), g_object_unref(cur), cur = t)
    if (s->channel) {
        REPLACE(gdk_pixbuf_copy(cur));
        img_channel(cur, s->channel, s->gray);
    }
    if (s->blursharp < 0)
        REPLACE(img_blur(cur, -s->blursharp / 10.0 * k));
    else if (s->blursharp > 0)
        REPLACE(img_unsharp(cur, s->blursharp / 50.0, MAX(0.5, 1.5 * k), 0));
    if (s->edge != EDGE_NONE) {
        GdkPixbuf *e = img_edges(cur, s->edge, s->sigma * k, s->gain, s->threshold);
        if (s->invert)
            img_negative(e);
        if (s->mix > 0) {   /* blend the edge map with the image underneath */
            int w = gdk_pixbuf_get_width(e), h = gdk_pixbuf_get_height(e), nc = gdk_pixbuf_get_n_channels(e);
            int rs = gdk_pixbuf_get_rowstride(e), rs2 = gdk_pixbuf_get_rowstride(cur);
            guchar *pe = gdk_pixbuf_get_pixels(e);
            const guchar *pc = gdk_pixbuf_read_pixels(cur);
            double m = s->mix / 100.0;
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w * nc; x++)
                    if (x % nc < 3) {
                        guchar *a = pe + (gsize)y * rs + x;
                        *a = (guchar)lround(*a * (1 - m) + pc[(gsize)y * rs2 + x] * m);
                    }
        }
        REPLACE(e);
    }
    if (s->bright || s->contrast) {
        REPLACE(gdk_pixbuf_copy(cur));
        img_lighting(cur, s->bright, s->contrast, 1.0);
    }
#undef REPLACE
    return cur;
}

/* ---------- controls <-> step ---------- */

static Step current(Lab *l)
{
    Step s = neutral;
    for (int i = 0; i < 4; i++)
        if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(l->chan[i])))
            s.channel = i;
    for (int i = 0; i < EDGE_COUNT; i++)
        if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(l->edge[i])))
            s.edge = i;
    s.gray = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(l->gray));
    s.invert = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(l->invert));
    s.blursharp = gtk_range_get_value(GTK_RANGE(l->blursharp));
    s.bright = gtk_range_get_value(GTK_RANGE(l->bright));
    s.contrast = gtk_range_get_value(GTK_RANGE(l->contrast));
    s.sigma = gtk_range_get_value(GTK_RANGE(l->sigma));
    s.gain = gtk_range_get_value(GTK_RANGE(l->gain));
    s.threshold = gtk_range_get_value(GTK_RANGE(l->threshold));
    s.mix = gtk_range_get_value(GTK_RANGE(l->mix));
    return s;
}

static void set_controls(Lab *l, const Step *s)
{
    l->lock = TRUE;
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(l->chan[s->channel]), TRUE);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(l->edge[s->edge]), TRUE);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(l->gray), s->gray);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(l->invert), s->invert);
    gtk_range_set_value(GTK_RANGE(l->blursharp), s->blursharp);
    gtk_range_set_value(GTK_RANGE(l->bright), s->bright);
    gtk_range_set_value(GTK_RANGE(l->contrast), s->contrast);
    gtk_range_set_value(GTK_RANGE(l->sigma), s->sigma);
    gtk_range_set_value(GTK_RANGE(l->gain), s->gain);
    gtk_range_set_value(GTK_RANGE(l->threshold), s->threshold);
    gtk_range_set_value(GTK_RANGE(l->mix), s->mix);
    l->lock = FALSE;
}

static char *describe(const Step *s)
{
    static const char *ch[] = {"", "Red", "Green", "Blue"};
    GString *g = g_string_new(NULL);
    if (s->channel)
        g_string_append_printf(g, "%s%s, ", ch[s->channel], s->gray ? " (gray)" : "");
    if (s->blursharp < 0)
        g_string_append_printf(g, "Blur %.1f px, ", -s->blursharp / 10.0);
    else if (s->blursharp > 0)
        g_string_append_printf(g, "Sharpen %.0f%%, ", s->blursharp * 2);
    if (s->edge)
        g_string_append_printf(g, "%s edges%s, ", edge_names[s->edge], s->invert ? " (inverted)" : "");
    if (s->bright || s->contrast)
        g_string_append_printf(g, "Brightness %+.0f Contrast %+.0f, ", s->bright, s->contrast);
    if (g->len >= 2)
        g_string_truncate(g, g->len - 2);
    return g_string_free(g, FALSE);
}

static void update_labels(Lab *l)
{
    GString *g = g_string_new(NULL);
    for (int i = 0; i < l->nsteps; i++) {
        char *d = describe(&l->steps[i]);
        g_string_append_printf(g, "%d. %s\n", i + 1, d);
        g_free(d);
    }
    if (!l->nsteps)
        g_string_append(g, "No steps kept yet: the edit being set up is shown on top of the original.");
    else
        g_string_truncate(g, g->len - 1);
    gtk_label_set_text(GTK_LABEL(l->steps_lbl), g->str);
    g_string_free(g, TRUE);
    gtk_widget_set_sensitive(l->undo, l->nsteps > 0);

    Step s = current(l);
    gtk_widget_set_sensitive(l->gray, s.channel != 0);
    gtk_widget_set_sensitive(l->edge_box, s.edge != EDGE_NONE);
    gtk_widget_set_sensitive(l->gain, s.edge != EDGE_NONE && s.edge != EDGE_CANNY);
    char *t = g_strdup_printf("%d × %d   %s   Hold the left button on the image to see the original",
                              gdk_pixbuf_get_width(l->img), gdk_pixbuf_get_height(l->img),
                              l->k < 1 ? "(preview at reduced size)" : "");
    gtk_label_set_text(GTK_LABEL(l->status), t);
    g_free(t);
}

/* ---------- preview ---------- */

static void rebuild_base(Lab *l)
{
    g_clear_object(&l->base);
    l->base = g_object_ref(l->proxy);
    for (int i = 0; i < l->nsteps; i++) {
        GdkPixbuf *t = run_step(l->base, &l->steps[i], l->k);
        g_object_unref(l->base);
        l->base = t;
    }
}

static gboolean render(gpointer data)
{
    Lab *l = data;
    l->idle = 0;
    Step s = current(l);
    GdkPixbuf *r = run_step(l->base, &s, l->k);
    if (l->surf)
        cairo_surface_destroy(l->surf);
    l->surf = pixbuf_to_surface(r);
    g_clear_object(&l->shown);
    l->shown = r;
    gtk_widget_queue_draw(l->area);
    return G_SOURCE_REMOVE;
}

static void changed(Lab *l)
{
    if (l->lock)
        return;
    update_labels(l);
    if (!l->idle)
        l->idle = g_idle_add(render, l);
}

static gboolean on_draw(GtkWidget *w, cairo_t *cr, Lab *l)
{
    int aw = gtk_widget_get_allocated_width(w), ah = gtk_widget_get_allocated_height(w);
    cairo_set_source_rgb(cr, 0.16, 0.16, 0.17);
    cairo_paint(cr);
    cairo_surface_t *sf = l->peek ? l->orig : l->surf;
    if (!sf)
        return TRUE;
    int iw = cairo_image_surface_get_width(sf), ih = cairo_image_surface_get_height(sf);
    double s = MIN(MIN((aw - 20.0) / iw, (ah - 20.0) / ih), 1.0 / l->k);
    cairo_translate(cr, floor((aw - iw * s) / 2), floor((ah - ih * s) / 2));
    cairo_scale(cr, s, s);
    cairo_set_source_surface(cr, sf, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
    cairo_paint(cr);
    return TRUE;
}

static gboolean on_press(GtkWidget *w, GdkEventButton *e, Lab *l)
{
    gtk_widget_grab_focus(w);
    if (e->button == 1) {
        l->peek = TRUE;
        gtk_widget_queue_draw(w);
    }
    return TRUE;
}

static gboolean on_release(GtkWidget *w, GdkEventButton *e, Lab *l)
{
    if (e->button == 1) {
        l->peek = FALSE;
        gtk_widget_queue_draw(w);
    }
    return TRUE;
}

/* ---------- actions ---------- */

static void on_changed(GtkWidget *w, Lab *l)
{
    if (GTK_IS_TOGGLE_BUTTON(w) && GTK_IS_RADIO_BUTTON(w) && !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(w)))
        return;   /* the radio group reports the button that was released too */
    changed(l);
}

static void on_keep(GtkButton *b, Lab *l)
{
    Step s = current(l);
    if (is_neutral(&s) || l->nsteps >= MAX_STEPS)
        return;
    l->steps[l->nsteps++] = s;
    GdkPixbuf *t = run_step(l->base, &s, l->k);
    g_object_unref(l->base);
    l->base = t;
    set_controls(l, &neutral);
    changed(l);
}

static void on_undo(GtkButton *b, Lab *l)
{
    if (!l->nsteps)
        return;
    Step s = l->steps[--l->nsteps];
    rebuild_base(l);
    set_controls(l, &s);   /* back to editing the step just removed */
    changed(l);
}

static void on_reset(GtkButton *b, Lab *l)
{
    l->nsteps = 0;
    rebuild_base(l);
    set_controls(l, &neutral);
    changed(l);
}

static void on_cancel(GtkButton *b, Lab *l)
{
    gtk_widget_destroy(l->win);
}

static void on_apply(GtkButton *b, Lab *l)
{
    Step s = current(l);
    if (l->done && (l->nsteps || !is_neutral(&s))) {
        GdkWindow *gw = gtk_widget_get_window(l->win);
        GdkCursor *cur = gdk_cursor_new_from_name(gtk_widget_get_display(l->win), "wait");
        gdk_window_set_cursor(gw, cur);
        while (gtk_events_pending())
            gtk_main_iteration();
        GdkPixbuf *r = g_object_ref(l->img);
        for (int i = 0; i <= l->nsteps; i++) {
            GdkPixbuf *t = run_step(r, i < l->nsteps ? &l->steps[i] : &s, 1.0);
            g_object_unref(r);
            r = t;
        }
        if (r == l->img) {   /* nothing actually changed it: hand over a copy */
            g_object_unref(r);
            r = gdk_pixbuf_copy(l->img);
        }
        l->done(r, l->data);
        g_object_unref(cur);
    }
    gtk_widget_destroy(l->win);
}

static gboolean on_key(GtkWidget *w, GdkEventKey *e, Lab *l)
{
    switch (e->keyval) {
    case GDK_KEY_Escape: gtk_widget_destroy(l->win); return TRUE;
    case GDK_KEY_Return: case GDK_KEY_KP_Enter: on_apply(NULL, l); return TRUE;
    case GDK_KEY_z:
        if (!(e->state & GDK_CONTROL_MASK)) return FALSE;
        on_undo(NULL, l); return TRUE;
    default: return FALSE;
    }
}

static void on_destroy(GtkWidget *w, Lab *l)
{
    if (l->idle)
        g_source_remove(l->idle);
    g_object_unref(l->img);
    g_object_unref(l->proxy);
    g_clear_object(&l->base);
    g_clear_object(&l->shown);
    if (l->surf)
        cairo_surface_destroy(l->surf);
    cairo_surface_destroy(l->orig);
    g_free(l);
}

/* ---------- window ---------- */

static GtkWidget *slider(Lab *l, double min, double max, double step, int digits, double def)
{
    GtkWidget *s = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, min, max, step);
    gtk_scale_set_digits(GTK_SCALE(s), digits);
    gtk_scale_set_value_pos(GTK_SCALE(s), GTK_POS_RIGHT);
    gtk_range_set_value(GTK_RANGE(s), def);
    gtk_scale_add_mark(GTK_SCALE(s), def, GTK_POS_BOTTOM, NULL);
    gtk_widget_set_hexpand(s, TRUE);
    g_signal_connect(s, "value-changed", G_CALLBACK(on_changed), l);
    return s;
}

static GtkWidget *section(GtkWidget *panel, const char *title)
{
    GtkWidget *f = gtk_frame_new(NULL);
    GtkWidget *lb = gtk_label_new(NULL);
    char *mk = g_markup_printf_escaped("<b>%s</b>", title);
    gtk_label_set_markup(GTK_LABEL(lb), mk);
    g_free(mk);
    gtk_frame_set_label_widget(GTK_FRAME(f), lb);
    GtkWidget *g = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(g), 4);
    gtk_grid_set_column_spacing(GTK_GRID(g), 8);
    gtk_container_set_border_width(GTK_CONTAINER(g), 8);
    gtk_container_add(GTK_CONTAINER(f), g);
    gtk_box_pack_start(GTK_BOX(panel), f, FALSE, FALSE, 0);
    return g;
}

static void row(GtkWidget *grid, int r, const char *label, GtkWidget *w)
{
    GtkWidget *lb = gtk_label_new(label);
    gtk_widget_set_halign(lb, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(grid), lb, 0, r, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), w, 1, r, 1, 1);
}

/* toggle-style radio button */
static GtkWidget *choice(Lab *l, GtkWidget *group, const char *label, const char *tip)
{
    GtkWidget *b = gtk_radio_button_new_with_label_from_widget(group ? GTK_RADIO_BUTTON(group) : NULL, label);
    gtk_toggle_button_set_mode(GTK_TOGGLE_BUTTON(b), FALSE);
    gtk_widget_set_hexpand(b, TRUE);
    gtk_widget_set_focus_on_click(b, FALSE);
    if (tip)
        gtk_widget_set_tooltip_text(b, tip);
    g_signal_connect(b, "toggled", G_CALLBACK(on_changed), l);
    return b;
}

void lab_open(GtkWindow *parent, GdkPixbuf *img, RetouchDone done, gpointer data)
{
    Lab *l = g_new0(Lab, 1);
    l->img = g_object_ref(img);
    l->done = done;
    l->data = data;
    int iw = gdk_pixbuf_get_width(img), ih = gdk_pixbuf_get_height(img);
    l->k = MIN(1.0, (double)PREVIEW_MAX / MAX(iw, ih));
    l->proxy = l->k < 1 ? gdk_pixbuf_scale_simple(img, MAX(1, (int)lround(iw * l->k)), MAX(1, (int)lround(ih * l->k)),
                                                  GDK_INTERP_BILINEAR)
                        : g_object_ref(img);
    l->orig = pixbuf_to_surface(l->proxy);
    l->base = g_object_ref(l->proxy);

    l->win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(l->win), "Edit Lab – " APP_NAME);
    gtk_window_set_transient_for(GTK_WINDOW(l->win), parent);
    gtk_window_set_modal(GTK_WINDOW(l->win), TRUE);
    gtk_window_set_destroy_with_parent(GTK_WINDOW(l->win), TRUE);
    gtk_window_set_default_size(GTK_WINDOW(l->win), 1280, 860);

    l->area = gtk_drawing_area_new();
    gtk_widget_set_hexpand(l->area, TRUE);
    gtk_widget_set_vexpand(l->area, TRUE);
    gtk_widget_add_events(l->area, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK);
    gtk_widget_set_can_focus(l->area, TRUE);

    GtkWidget *panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(panel), 8);
    gtk_widget_set_size_request(panel, 360, -1);

    /* channels */
    GtkWidget *g = section(panel, "Channels");
    static const char *cn[] = {"All", "R", "G", "B"};
    static const char *ct[] = {"The full color image", "Red channel only", "Green channel only", "Blue channel only"};
    GtkWidget *cb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(cb), "linked");
    for (int i = 0; i < 4; i++) {
        l->chan[i] = choice(l, i ? l->chan[0] : NULL, cn[i], ct[i]);
        gtk_box_pack_start(GTK_BOX(cb), l->chan[i], TRUE, TRUE, 0);
    }
    gtk_grid_attach(GTK_GRID(g), cb, 0, 0, 2, 1);
    l->gray = gtk_check_button_new_with_mnemonic("Show the channel as _gray");
    g_signal_connect(l->gray, "toggled", G_CALLBACK(on_changed), l);
    gtk_grid_attach(GTK_GRID(g), l->gray, 0, 1, 2, 1);

    /* blur / sharpen, brightness / contrast */
    g = section(panel, "Blur / Sharpen");
    l->blursharp = slider(l, -100, 100, 1, 0, 0);
    gtk_widget_set_tooltip_text(l->blursharp, "Left: blur (up to 10 px), right: sharpen (up to 200%)");
    row(g, 0, "Blur ◂ ▸ Sharpen", l->blursharp);
    g = section(panel, "Brightness / Contrast");
    l->bright = slider(l, -100, 100, 1, 0, 0);
    l->contrast = slider(l, -100, 100, 1, 0, 0);
    row(g, 0, "Brightness", l->bright);
    row(g, 1, "Contrast", l->contrast);

    /* edges */
    g = section(panel, "Edge Detection");
    static const char *et[EDGE_COUNT] = {
        "No edge detection",
        "Sobel: 3×3 gradient, the classic all-round operator",
        "Prewitt: 3×3 gradient with flat weights",
        "Scharr: 3×3 gradient, most accurate edge direction",
        "Roberts cross: 2×2 diagonal gradient, thin and noise-sensitive",
        "Laplacian: second derivative, edges in every direction",
        "Canny: thin, connected edge lines (threshold sets the strong edges)",
        "Difference of Gaussians: band-pass edges, smoothing sets the scale",
    };
    GtkWidget *eg = gtk_grid_new();
    gtk_grid_set_column_homogeneous(GTK_GRID(eg), TRUE);
    gtk_grid_set_row_spacing(GTK_GRID(eg), 2);
    gtk_grid_set_column_spacing(GTK_GRID(eg), 2);
    for (int i = 0; i < EDGE_COUNT; i++) {
        l->edge[i] = choice(l, i ? l->edge[0] : NULL, edge_names[i], et[i]);
        gtk_grid_attach(GTK_GRID(eg), l->edge[i], i % 4, i / 4, 1, 1);
    }
    gtk_grid_attach(GTK_GRID(g), eg, 0, 0, 2, 1);
    l->edge_box = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(l->edge_box), 4);
    gtk_grid_set_column_spacing(GTK_GRID(l->edge_box), 8);
    l->sigma = slider(l, 0, 8, 0.1, 1, neutral.sigma);
    l->gain = slider(l, 0.2, 8, 0.1, 1, neutral.gain);
    l->threshold = slider(l, 0, 255, 1, 0, neutral.threshold);
    l->mix = slider(l, 0, 100, 1, 0, 0);
    gtk_widget_set_tooltip_text(l->sigma, "Gaussian smoothing before detection, in pixels: larger values keep only the bigger edges");
    gtk_widget_set_tooltip_text(l->threshold, "Edges weaker than this level are dropped; for Canny, the level of the strong edges");
    gtk_widget_set_tooltip_text(l->mix, "0: edges only, 100: the image only");
    row(l->edge_box, 0, "Smoothing (px)", l->sigma);
    row(l->edge_box, 1, "Strength", l->gain);
    row(l->edge_box, 2, "Threshold", l->threshold);
    row(l->edge_box, 3, "Mix with image (%)", l->mix);
    l->invert = gtk_check_button_new_with_mnemonic("_Invert (dark edges on white)");
    g_signal_connect(l->invert, "toggled", G_CALLBACK(on_changed), l);
    gtk_grid_attach(GTK_GRID(l->edge_box), l->invert, 0, 4, 2, 1);
    gtk_grid_attach(GTK_GRID(g), l->edge_box, 0, 1, 2, 1);

    /* steps */
    g = section(panel, "Steps");
    GtkWidget *sb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    GtkWidget *keep = gtk_button_new_with_mnemonic("_Keep Step");
    gtk_widget_set_tooltip_text(keep, "Keep the current edit and start a new one on top of it (for example blur, then edges)");
    l->undo = gtk_button_new_with_mnemonic("_Undo Step");
    gtk_widget_set_tooltip_text(l->undo, "Remove the last kept step and edit it again (Ctrl+Z)");
    GtkWidget *reset = gtk_button_new_with_mnemonic("_Reset to Original");
    gtk_widget_set_tooltip_text(reset, "Drop every step and edit: back to the original image");
    gtk_box_pack_start(GTK_BOX(sb), keep, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(sb), l->undo, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(sb), reset, TRUE, TRUE, 0);
    gtk_grid_attach(GTK_GRID(g), sb, 0, 0, 2, 1);
    l->steps_lbl = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(l->steps_lbl), 0);
    gtk_label_set_line_wrap(GTK_LABEL(l->steps_lbl), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(l->steps_lbl), 40);
    gtk_grid_attach(GTK_GRID(g), l->steps_lbl, 0, 1, 2, 1);

    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), TRUE);
    gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(scroll), TRUE);
    gtk_scrolled_window_set_min_content_width(GTK_SCROLLED_WINDOW(scroll), 380);
    gtk_scrolled_window_set_max_content_width(GTK_SCROLLED_WINDOW(scroll), 380);
    gtk_container_add(GTK_CONTAINER(scroll), panel);
    gtk_widget_set_hexpand(scroll, FALSE);   /* the sliders' hexpand would otherwise widen the panel */

    GtkWidget *mid = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_box_pack_start(GTK_BOX(mid), l->area, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(mid), gtk_separator_new(GTK_ORIENTATION_VERTICAL), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(mid), scroll, FALSE, FALSE, 0);

    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(bar), 6);
    l->status = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(l->status), 0);
    gtk_label_set_ellipsize(GTK_LABEL(l->status), PANGO_ELLIPSIZE_END);
    gtk_box_pack_start(GTK_BOX(bar), l->status, TRUE, TRUE, 0);
    GtkWidget *cancel = gtk_button_new_with_mnemonic("_Cancel");
    GtkWidget *apply = gtk_button_new_with_mnemonic("_Apply");
    gtk_style_context_add_class(gtk_widget_get_style_context(apply), "suggested-action");
    gtk_box_pack_start(GTK_BOX(bar), cancel, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), apply, FALSE, FALSE, 0);

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_pack_start(GTK_BOX(box), mid, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), bar, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(l->win), box);

    g_signal_connect(l->area, "draw", G_CALLBACK(on_draw), l);
    g_signal_connect(l->area, "button-press-event", G_CALLBACK(on_press), l);
    g_signal_connect(l->area, "button-release-event", G_CALLBACK(on_release), l);
    g_signal_connect(keep, "clicked", G_CALLBACK(on_keep), l);
    g_signal_connect(l->undo, "clicked", G_CALLBACK(on_undo), l);
    g_signal_connect(reset, "clicked", G_CALLBACK(on_reset), l);
    g_signal_connect(cancel, "clicked", G_CALLBACK(on_cancel), l);
    g_signal_connect(apply, "clicked", G_CALLBACK(on_apply), l);
    g_signal_connect(l->win, "key-press-event", G_CALLBACK(on_key), l);
    g_signal_connect(l->win, "destroy", G_CALLBACK(on_destroy), l);
    gtk_widget_show_all(l->win);
    update_labels(l);
    render(l);
    gtk_widget_grab_focus(l->area);
}
