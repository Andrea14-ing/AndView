/* rotate.c - rotate / straighten board: live preview with a guide grid, a straighten line
 * drawn on the image, and automatic cropping of the empty corners. */
#include "common.h"
#include <math.h>
#include <string.h>

static const char *mode_names[] = {
    "Auto crop (keep aspect ratio)", "Auto crop (largest area)", "Keep original size", "Expand canvas",
};
static const char *line_names[] = {"Auto", "Horizontal", "Vertical"};

/* remembered for the session */
static int last_mode = ROT_CROP, last_line = 0, last_grid = 1, last_spacing = 40;

typedef struct {
    GtkWidget *win, *area, *scale, *spin, *mode, *line, *grid, *spacing, *bgbtn, *status;
    GdkPixbuf *img;
    cairo_surface_t *surf, *disp;
    double disp_s;
    int iw, ih;
    gboolean drawing, lock;
    double lx0, ly0, lx1, ly1;   /* straighten line, widget coordinates */
    RetouchDone done;
    gpointer data;
} Rot;

static double angle(Rot *r)
{
    return gtk_spin_button_get_value(GTK_SPIN_BUTTON(r->spin));
}

static int mode(Rot *r)
{
    return MAX(0, gtk_combo_box_get_active(GTK_COMBO_BOX(r->mode)));
}

/* Scale that fits the whole rotated image (its bounding box) in the drawing area. */
static double view_scale(Rot *r)
{
    int aw = gtk_widget_get_allocated_width(r->area), ah = gtk_widget_get_allocated_height(r->area);
    double bw, bh;
    img_rotate_size(r->iw, r->ih, angle(r), ROT_EXPAND, &bw, &bh);
    return CLAMP(MIN((aw - 40.0) / bw, (ah - 40.0) / bh), 0.01, 4.0);
}

static void update_status(Rot *r)
{
    double ow, oh;
    int m = mode(r);
    img_rotate_size(r->iw, r->ih, angle(r), m, &ow, &oh);
    int w = (int)(m <= ROT_CROP_MAX ? floor(ow - 1e-6) : ceil(ow - 1e-6));
    int h = (int)(m <= ROT_CROP_MAX ? floor(oh - 1e-6) : ceil(oh - 1e-6));
    char *t = g_strdup_printf("Angle %.2f°   Result %d × %d (%.1f MP)   "
                              "Drag on the image along a line that should be level or upright to straighten it",
                              angle(r), w, h, w * (double)h / 1e6);
    gtk_label_set_text(GTK_LABEL(r->status), t);
    g_free(t);
}

static void changed(Rot *r)
{
    gtk_widget_set_sensitive(r->bgbtn, mode(r) >= ROT_KEEP);
    gtk_widget_set_sensitive(r->spacing, gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(r->grid)));
    update_status(r);
    gtk_widget_queue_draw(r->area);
}

static void set_angle(Rot *r, double a)
{
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(r->spin), CLAMP(a, -45.0, 45.0));
}

/* ---------- drawing ---------- */

static void ensure_disp(Rot *r)
{
    int aw = gtk_widget_get_allocated_width(r->area), ah = gtk_widget_get_allocated_height(r->area);
    double ds = CLAMP(MIN((aw - 40.0) / r->iw, (ah - 40.0) / r->ih), 0.01, 1.0);
    if (r->disp && fabs(r->disp_s - ds) < 1e-9)
        return;
    if (r->disp)
        cairo_surface_destroy(r->disp);
    r->disp = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, MAX(1, (int)ceil(r->iw * ds)),
                                         MAX(1, (int)ceil(r->ih * ds)));
    cairo_t *dc = cairo_create(r->disp);
    cairo_scale(dc, ds, ds);
    cairo_set_source_surface(dc, r->surf, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(dc), CAIRO_FILTER_GOOD);
    cairo_paint(dc);
    cairo_destroy(dc);
    r->disp_s = ds;
}

static gboolean on_draw(GtkWidget *w, cairo_t *cr, Rot *r)
{
    int aw = gtk_widget_get_allocated_width(w), ah = gtk_widget_get_allocated_height(w);
    cairo_set_source_rgb(cr, 0.16, 0.16, 0.17);
    cairo_paint(cr);
    ensure_disp(r);

    double s = view_scale(r), a = angle(r), cx = aw / 2.0, cy = ah / 2.0, ow, oh;
    int m = mode(r);
    img_rotate_size(r->iw, r->ih, a, m, &ow, &oh);
    double rx = cx - ow * s / 2, ry = cy - oh * s / 2, rw = ow * s, rh = oh * s;

    if (m >= ROT_KEEP) {
        GdkRGBA bg;
        gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(r->bgbtn), &bg);
        gdk_cairo_set_source_rgba(cr, &bg);
        cairo_rectangle(cr, rx, ry, rw, rh);
        cairo_fill(cr);
    }

    cairo_save(cr);
    cairo_translate(cr, cx, cy);
    cairo_rotate(cr, a * G_PI / 180.0);
    cairo_scale(cr, s / r->disp_s, s / r->disp_s);
    cairo_translate(cr, -r->iw * r->disp_s / 2, -r->ih * r->disp_s / 2);
    cairo_set_source_surface(cr, r->disp, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
    cairo_paint(cr);
    cairo_restore(cr);

    /* what falls outside the result is dimmed */
    cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
    cairo_rectangle(cr, 0, 0, aw, ah);
    cairo_rectangle(cr, rx, ry, rw, rh);
    cairo_set_source_rgba(cr, 0.16, 0.16, 0.17, 0.75);
    cairo_fill(cr);
    cairo_set_fill_rule(cr, CAIRO_FILL_RULE_WINDING);

    if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(r->grid))) {
        double sp = gtk_spin_button_get_value(GTK_SPIN_BUTTON(r->spacing));
        cairo_save(cr);
        cairo_rectangle(cr, rx, ry, rw, rh);
        cairo_clip(cr);
        /* lines run from the center outwards so the grid stays centered on the result */
        for (int pass = 0; pass < 2; pass++) {
            cairo_set_line_width(cr, 1);
            if (pass == 0)
                cairo_set_source_rgba(cr, 0, 0, 0, 0.35);
            else
                cairo_set_source_rgba(cr, 1, 1, 1, 0.55);
            double off = pass == 0 ? 1.0 : 0.0;
            for (double x = 0; x <= rw / 2 + sp; x += sp)
                for (int sg = -1; sg <= 1; sg += 2) {
                    double gx = floor(cx + sg * x) + 0.5 + off;
                    cairo_move_to(cr, gx, ry);
                    cairo_line_to(cr, gx, ry + rh);
                    if (x == 0)
                        break;
                }
            for (double y = 0; y <= rh / 2 + sp; y += sp)
                for (int sg = -1; sg <= 1; sg += 2) {
                    double gy = floor(cy + sg * y) + 0.5 + off;
                    cairo_move_to(cr, rx, gy);
                    cairo_line_to(cr, rx + rw, gy);
                    if (y == 0)
                        break;
                }
            cairo_stroke(cr);
        }
        cairo_restore(cr);
    }

    cairo_set_line_width(cr, 1);
    cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_rectangle(cr, floor(rx) + 0.5, floor(ry) + 0.5, floor(rw), floor(rh));
    cairo_stroke(cr);

    if (r->drawing) {
        cairo_set_line_width(cr, 2);
        cairo_set_source_rgb(cr, 1, 0.85, 0.1);
        cairo_move_to(cr, r->lx0, r->ly0);
        cairo_line_to(cr, r->lx1, r->ly1);
        cairo_stroke(cr);
        for (int i = 0; i < 2; i++) {
            cairo_arc(cr, i ? r->lx1 : r->lx0, i ? r->ly1 : r->ly0, 4, 0, 2 * G_PI);
            cairo_fill(cr);
        }
    }
    return TRUE;
}

/* ---------- straighten line ---------- */

/* Rotation that makes the drawn line level (or upright), relative to the current angle. */
static gboolean line_correction(Rot *r, double *corr)
{
    double dx = r->lx1 - r->lx0, dy = r->ly1 - r->ly0;
    if (hypot(dx, dy) < 10)
        return FALSE;
    double phi = atan2(dy, dx) * 180.0 / G_PI;   /* screen angle, clockwise positive */
    if (phi > 90) phi -= 180;
    if (phi <= -90) phi += 180;                  /* now in (-90, 90] */
    int kind = gtk_combo_box_get_active(GTK_COMBO_BOX(r->line));
    gboolean vertical = kind == 2 || (kind == 0 && fabs(phi) > 45);
    if (vertical)
        phi -= phi > 0 ? 90 : -90;
    *corr = -phi;
    return TRUE;
}

static gboolean on_press(GtkWidget *w, GdkEventButton *e, Rot *r)
{
    gtk_widget_grab_focus(w);
    if (e->button != 1)
        return FALSE;
    r->drawing = TRUE;
    r->lx0 = r->lx1 = e->x;
    r->ly0 = r->ly1 = e->y;
    gtk_widget_queue_draw(w);
    return TRUE;
}

static gboolean on_motion(GtkWidget *w, GdkEventMotion *e, Rot *r)
{
    if (!r->drawing)
        return FALSE;
    r->lx1 = e->x;
    r->ly1 = e->y;
    double corr;
    if (line_correction(r, &corr)) {
        char *t = g_strdup_printf("Straighten line: the image will turn by %+.2f° (new angle %.2f°)", corr,
                                  CLAMP(angle(r) + corr, -45.0, 45.0));
        gtk_label_set_text(GTK_LABEL(r->status), t);
        g_free(t);
    }
    gtk_widget_queue_draw(w);
    return TRUE;
}

static gboolean on_release(GtkWidget *w, GdkEventButton *e, Rot *r)
{
    if (e->button != 1 || !r->drawing)
        return FALSE;
    r->lx1 = e->x;
    r->ly1 = e->y;
    r->drawing = FALSE;
    double corr;
    if (line_correction(r, &corr))
        set_angle(r, angle(r) + corr);
    changed(r);
    return TRUE;
}

/* ---------- controls ---------- */

static void on_scale(GtkRange *rg, Rot *r)
{
    if (r->lock)
        return;
    r->lock = TRUE;
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(r->spin), gtk_range_get_value(rg));
    r->lock = FALSE;
    changed(r);
}

static void on_spin(GtkSpinButton *sb, Rot *r)
{
    if (!r->lock) {
        r->lock = TRUE;
        gtk_range_set_value(GTK_RANGE(r->scale), gtk_spin_button_get_value(sb));
        r->lock = FALSE;
    }
    changed(r);
}

static void on_option(GtkWidget *w, Rot *r)
{
    changed(r);
}

static void on_reset(GtkButton *b, Rot *r)
{
    set_angle(r, 0);
}

static void on_cancel(GtkButton *b, Rot *r)
{
    gtk_widget_destroy(r->win);
}

static void on_apply(GtkButton *b, Rot *r)
{
    if (r->done && fabs(angle(r)) > 1e-6) {
        GdkRGBA bg;
        gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(r->bgbtn), &bg);
        GdkWindow *gw = gtk_widget_get_window(r->win);
        GdkCursor *cur = gdk_cursor_new_from_name(gtk_widget_get_display(r->win), "wait");
        gdk_window_set_cursor(gw, cur);
        while (gtk_events_pending())
            gtk_main_iteration();
        r->done(img_rotate_any(r->img, angle(r), mode(r), &bg), r->data);
        g_object_unref(cur);
    }
    gtk_widget_destroy(r->win);
}

static gboolean on_key(GtkWidget *w, GdkEventKey *e, Rot *r)
{
    GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(r->win));
    gboolean typing = focus && GTK_IS_ENTRY(focus);
    double step = e->state & GDK_SHIFT_MASK ? 1.0 : 0.1;
    switch (e->keyval) {
    case GDK_KEY_Escape: gtk_widget_destroy(r->win); return TRUE;
    case GDK_KEY_Return: case GDK_KEY_KP_Enter: on_apply(NULL, r); return TRUE;
    case GDK_KEY_Left: case GDK_KEY_Down:
        if (typing) return FALSE;
        set_angle(r, angle(r) - step); return TRUE;
    case GDK_KEY_Right: case GDK_KEY_Up:
        if (typing) return FALSE;
        set_angle(r, angle(r) + step); return TRUE;
    case GDK_KEY_g:
        if (typing) return FALSE;
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(r->grid),
                                     !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(r->grid)));
        return TRUE;
    default: return FALSE;
    }
}

static void on_size(GtkWidget *w, GdkRectangle *a, Rot *r)
{
    gtk_widget_queue_draw(w);
}

static void on_destroy(GtkWidget *w, Rot *r)
{
    last_mode = mode(r);
    last_line = gtk_combo_box_get_active(GTK_COMBO_BOX(r->line));
    last_grid = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(r->grid));
    last_spacing = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(r->spacing));
    g_object_unref(r->img);
    cairo_surface_destroy(r->surf);
    if (r->disp)
        cairo_surface_destroy(r->disp);
    g_free(r);
}

static GtkWidget *combo(const char **names, int n, int active)
{
    GtkWidget *c = gtk_combo_box_text_new();
    for (int i = 0; i < n; i++)
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(c), names[i]);
    gtk_combo_box_set_active(GTK_COMBO_BOX(c), active);
    return c;
}

/* ---------- window ---------- */

void rotate_open(GtkWindow *parent, GdkPixbuf *img, RetouchDone done, gpointer data)
{
    Rot *r = g_new0(Rot, 1);
    r->img = g_object_ref(img);
    r->iw = gdk_pixbuf_get_width(img);
    r->ih = gdk_pixbuf_get_height(img);
    r->surf = pixbuf_to_surface(img);
    r->done = done;
    r->data = data;

    r->win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(r->win), "Rotate / Straighten – " APP_NAME);
    gtk_window_set_transient_for(GTK_WINDOW(r->win), parent);
    gtk_window_set_modal(GTK_WINDOW(r->win), TRUE);
    gtk_window_set_destroy_with_parent(GTK_WINDOW(r->win), TRUE);
    gtk_window_set_default_size(GTK_WINDOW(r->win), 1200, 820);

    GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(top), 6);
    gtk_box_pack_start(GTK_BOX(top), gtk_label_new("Angle:"), FALSE, FALSE, 0);
    r->scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, -45, 45, 0.1);
    gtk_scale_set_draw_value(GTK_SCALE(r->scale), FALSE);
    gtk_scale_add_mark(GTK_SCALE(r->scale), 0, GTK_POS_BOTTOM, NULL);
    gtk_widget_set_size_request(r->scale, 260, -1);
    gtk_box_pack_start(GTK_BOX(top), r->scale, TRUE, TRUE, 0);
    r->spin = gtk_spin_button_new_with_range(-45, 45, 0.01);
    gtk_spin_button_set_digits(GTK_SPIN_BUTTON(r->spin), 2);
    gtk_spin_button_set_increments(GTK_SPIN_BUTTON(r->spin), 0.1, 1);
    gtk_range_set_value(GTK_RANGE(r->scale), 0);   /* both start at their minimum otherwise */
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(r->spin), 0);
    gtk_widget_set_tooltip_text(r->spin, "Degrees, clockwise positive (arrow keys: ±0.1°, with Shift ±1°)");
    gtk_box_pack_start(GTK_BOX(top), r->spin, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(top), gtk_label_new("°"), FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(top), gtk_label_new("Result:"), FALSE, FALSE, 12);
    r->mode = combo(mode_names, G_N_ELEMENTS(mode_names), last_mode);
    gtk_widget_set_tooltip_text(r->mode, "Auto crop removes the empty corners left by the rotation");
    gtk_box_pack_start(GTK_BOX(top), r->mode, FALSE, FALSE, 0);
    GdkRGBA black = {0, 0, 0, 1};
    r->bgbtn = gtk_color_button_new_with_rgba(&black);
    gtk_widget_set_tooltip_text(r->bgbtn, "Fill color for the empty corners");
    gtk_box_pack_start(GTK_BOX(top), r->bgbtn, FALSE, FALSE, 0);

    GtkWidget *top2 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(top2), 6);
    r->grid = gtk_check_button_new_with_mnemonic("_Grid");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(r->grid), last_grid);
    gtk_widget_set_tooltip_text(r->grid, "Show guide lines to judge horizontals and verticals (G)");
    gtk_box_pack_start(GTK_BOX(top2), r->grid, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(top2), gtk_label_new("spacing"), FALSE, FALSE, 0);
    r->spacing = gtk_spin_button_new_with_range(10, 300, 5);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(r->spacing), last_spacing);
    gtk_box_pack_start(GTK_BOX(top2), r->spacing, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(top2), gtk_label_new("px"), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(top2), gtk_label_new("Straighten line:"), FALSE, FALSE, 18);
    r->line = combo(line_names, G_N_ELEMENTS(line_names), last_line);
    gtk_widget_set_tooltip_text(r->line,
        "What the line you draw on the image should become. Auto: horizontal if the line is closer "
        "to horizontal, vertical otherwise");
    gtk_box_pack_start(GTK_BOX(top2), r->line, FALSE, FALSE, 0);

    r->area = gtk_drawing_area_new();
    gtk_widget_set_hexpand(r->area, TRUE);
    gtk_widget_set_vexpand(r->area, TRUE);
    gtk_widget_add_events(r->area, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK);
    gtk_widget_set_can_focus(r->area, TRUE);

    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(bar), 6);
    r->status = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(r->status), 0);
    gtk_label_set_ellipsize(GTK_LABEL(r->status), PANGO_ELLIPSIZE_END);
    gtk_box_pack_start(GTK_BOX(bar), r->status, TRUE, TRUE, 0);
    GtkWidget *reset = gtk_button_new_with_mnemonic("_Reset");
    GtkWidget *cancel = gtk_button_new_with_mnemonic("_Cancel");
    GtkWidget *apply = gtk_button_new_with_mnemonic("_Apply");
    gtk_style_context_add_class(gtk_widget_get_style_context(apply), "suggested-action");
    gtk_box_pack_start(GTK_BOX(bar), reset, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), cancel, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), apply, FALSE, FALSE, 0);

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_pack_start(GTK_BOX(box), top, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), top2, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), r->area, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(box), bar, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(r->win), box);

    g_signal_connect(r->area, "draw", G_CALLBACK(on_draw), r);
    g_signal_connect(r->area, "button-press-event", G_CALLBACK(on_press), r);
    g_signal_connect(r->area, "motion-notify-event", G_CALLBACK(on_motion), r);
    g_signal_connect(r->area, "button-release-event", G_CALLBACK(on_release), r);
    g_signal_connect(r->area, "size-allocate", G_CALLBACK(on_size), r);
    g_signal_connect(r->scale, "value-changed", G_CALLBACK(on_scale), r);
    g_signal_connect(r->spin, "value-changed", G_CALLBACK(on_spin), r);
    g_signal_connect(r->mode, "changed", G_CALLBACK(on_option), r);
    g_signal_connect(r->grid, "toggled", G_CALLBACK(on_option), r);
    g_signal_connect(r->spacing, "value-changed", G_CALLBACK(on_option), r);
    g_signal_connect(r->bgbtn, "color-set", G_CALLBACK(on_option), r);
    g_signal_connect(reset, "clicked", G_CALLBACK(on_reset), r);
    g_signal_connect(cancel, "clicked", G_CALLBACK(on_cancel), r);
    g_signal_connect(apply, "clicked", G_CALLBACK(on_apply), r);
    g_signal_connect(r->win, "key-press-event", G_CALLBACK(on_key), r);
    g_signal_connect(r->win, "destroy", G_CALLBACK(on_destroy), r);
    gtk_widget_show_all(r->win);
    changed(r);
    gtk_widget_grab_focus(r->area);
}
