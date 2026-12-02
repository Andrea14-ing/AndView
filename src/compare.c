/* compare.c - side-by-side comparison of 2-4 images with synchronized zoom and pan */
#include "common.h"

typedef struct {
    GtkWidget *win;
    int n;
    GdkPixbuf *pb[4];
    cairo_surface_t *surf[4];
    char *name[4];
    GtkWidget *area[4];
    double z, cx, cy;          /* zoom relative to fit; view center in 0..1 image coordinates */
    gboolean drag;
    double dx, dy, dcx, dcy;
} Compare;

static void geom(Compare *c, int i, GtkWidget *w, double *s, double *ox, double *oy)
{
    int aw = gtk_widget_get_allocated_width(w), ah = gtk_widget_get_allocated_height(w);
    int iw = gdk_pixbuf_get_width(c->pb[i]), ih = gdk_pixbuf_get_height(c->pb[i]);
    double fit = MIN(MIN((double)aw / iw, (double)ah / ih), 1.0);
    *s = fit * c->z;
    *ox = aw / 2.0 - c->cx * iw * *s;
    *oy = ah / 2.0 - c->cy * ih * *s;
}

static void redraw_all(Compare *c)
{
    for (int i = 0; i < c->n; i++)
        gtk_widget_queue_draw(c->area[i]);
}

static gboolean on_draw(GtkWidget *w, cairo_t *cr, Compare *c)
{
    int i = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "idx"));
    cairo_set_source_rgb(cr, 0.12, 0.12, 0.13);
    cairo_paint(cr);
    double s, ox, oy;
    geom(c, i, w, &s, &ox, &oy);
    cairo_save(cr);
    cairo_translate(cr, ox, oy);
    cairo_scale(cr, s, s);
    cairo_set_source_surface(cr, c->surf[i], 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), s >= 3 ? CAIRO_FILTER_NEAREST : CAIRO_FILTER_GOOD);
    cairo_rectangle(cr, 0, 0, gdk_pixbuf_get_width(c->pb[i]), gdk_pixbuf_get_height(c->pb[i]));
    cairo_fill(cr);
    cairo_restore(cr);

    char *t = g_strdup_printf("%s   %d × %d   %.0f%%", c->name[i], gdk_pixbuf_get_width(c->pb[i]),
                              gdk_pixbuf_get_height(c->pb[i]), s * 100);
    PangoLayout *l = gtk_widget_create_pango_layout(w, t);
    int tw, th;
    pango_layout_get_pixel_size(l, &tw, &th);
    cairo_set_source_rgba(cr, 0, 0, 0, 0.65);
    cairo_rectangle(cr, 0, 0, tw + 16, th + 10);
    cairo_fill(cr);
    cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_move_to(cr, 8, 5);
    pango_cairo_show_layout(cr, l);
    g_object_unref(l);
    g_free(t);
    return TRUE;
}

static gboolean on_scroll(GtkWidget *w, GdkEventScroll *e, Compare *c)
{
    if (e->direction == GDK_SCROLL_UP)
        c->z = MIN(c->z * 1.25, 60.0);
    else if (e->direction == GDK_SCROLL_DOWN)
        c->z = MAX(c->z / 1.25, 0.1);
    redraw_all(c);
    return TRUE;
}

static gboolean on_press(GtkWidget *w, GdkEventButton *e, Compare *c)
{
    if (e->type == GDK_2BUTTON_PRESS) {
        c->z = 1;
        c->cx = c->cy = 0.5;
        redraw_all(c);
        return TRUE;
    }
    c->drag = TRUE;
    c->dx = e->x, c->dy = e->y, c->dcx = c->cx, c->dcy = c->cy;
    return TRUE;
}

static gboolean on_motion(GtkWidget *w, GdkEventMotion *e, Compare *c)
{
    if (!c->drag)
        return FALSE;
    int i = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "idx"));
    double s, ox, oy;
    geom(c, i, w, &s, &ox, &oy);
    c->cx = CLAMP(c->dcx - (e->x - c->dx) / (gdk_pixbuf_get_width(c->pb[i]) * s), 0, 1);
    c->cy = CLAMP(c->dcy - (e->y - c->dy) / (gdk_pixbuf_get_height(c->pb[i]) * s), 0, 1);
    redraw_all(c);
    return TRUE;
}

static gboolean on_release(GtkWidget *w, GdkEventButton *e, Compare *c)
{
    c->drag = FALSE;
    return TRUE;
}

static gboolean on_key(GtkWidget *w, GdkEventKey *e, Compare *c)
{
    switch (e->keyval) {
    case GDK_KEY_Escape: gtk_widget_destroy(c->win); return TRUE;
    case GDK_KEY_plus: case GDK_KEY_KP_Add: case GDK_KEY_equal: c->z = MIN(c->z * 1.25, 60.0); break;
    case GDK_KEY_minus: case GDK_KEY_KP_Subtract: c->z = MAX(c->z / 1.25, 0.1); break;
    case GDK_KEY_0: c->z = 1; c->cx = c->cy = 0.5; break;
    case GDK_KEY_F11: case GDK_KEY_f: case GDK_KEY_Return: {
        GdkWindow *gw = gtk_widget_get_window(c->win);
        if (gdk_window_get_state(gw) & GDK_WINDOW_STATE_FULLSCREEN)
            gtk_window_unfullscreen(GTK_WINDOW(c->win));
        else
            gtk_window_fullscreen(GTK_WINDOW(c->win));
        return TRUE;
    }
    default: return FALSE;
    }
    redraw_all(c);
    return TRUE;
}

static void on_destroy(GtkWidget *w, Compare *c)
{
    for (int i = 0; i < c->n; i++) {
        g_object_unref(c->pb[i]);
        cairo_surface_destroy(c->surf[i]);
        g_free(c->name[i]);
    }
    g_free(c);
}

void compare_open(GtkWindow *parent, GPtrArray *files)
{
    Compare *c = g_new0(Compare, 1);
    c->z = 1;
    c->cx = c->cy = 0.5;
    for (guint i = 0; i < files->len && c->n < 4; i++) {
        GdkPixbuf *pb = load_image(g_ptr_array_index(files, i), NULL);
        if (!pb)
            continue;
        c->pb[c->n] = pb;
        c->surf[c->n] = gdk_cairo_surface_create_from_pixbuf(pb, 1, NULL);
        c->name[c->n] = g_filename_display_basename(g_ptr_array_index(files, i));
        c->n++;
    }
    if (c->n < 2) {
        msg(parent, GTK_MESSAGE_ERROR, "At least two readable images are needed for a comparison.");
        c->win = NULL;
        on_destroy(NULL, c);
        return;
    }

    c->win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(c->win), "Compare Images – " APP_NAME);
    gtk_window_set_default_size(GTK_WINDOW(c->win), 1400, 820);
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_homogeneous(GTK_GRID(grid), TRUE);
    gtk_grid_set_column_homogeneous(GTK_GRID(grid), TRUE);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 2);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 2);
    int cols = c->n == 4 ? 2 : c->n;
    for (int i = 0; i < c->n; i++) {
        GtkWidget *a = gtk_drawing_area_new();
        gtk_widget_set_hexpand(a, TRUE);
        gtk_widget_set_vexpand(a, TRUE);
        gtk_widget_add_events(a, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK |
                                     GDK_POINTER_MOTION_MASK | GDK_SCROLL_MASK);
        g_object_set_data(G_OBJECT(a), "idx", GINT_TO_POINTER(i));
        g_signal_connect(a, "draw", G_CALLBACK(on_draw), c);
        g_signal_connect(a, "scroll-event", G_CALLBACK(on_scroll), c);
        g_signal_connect(a, "button-press-event", G_CALLBACK(on_press), c);
        g_signal_connect(a, "button-release-event", G_CALLBACK(on_release), c);
        g_signal_connect(a, "motion-notify-event", G_CALLBACK(on_motion), c);
        gtk_grid_attach(GTK_GRID(grid), a, i % cols, i / cols, 1, 1);
        c->area[i] = a;
    }
    gtk_container_add(GTK_CONTAINER(c->win), grid);
    g_signal_connect(c->win, "key-press-event", G_CALLBACK(on_key), c);
    g_signal_connect(c->win, "destroy", G_CALLBACK(on_destroy), c);
    gtk_widget_show_all(c->win);
}
