/* crop.c - crop board: interactive crop rectangle with handles, aspect ratios and
 * rule-of-thirds guides; crops the image or saves the crop, losslessly for JPEG. */
#include "common.h"
#include <math.h>
#include <string.h>

enum { H_NONE = -1, H_MOVE = 8, H_NEW = 9 };

static const struct { const char *name; double ratio; } ratios[] = {
    {"Free", 0}, {"Original", -1}, {"1:1 (square)", 1}, {"4:3", 4.0 / 3}, {"3:2", 1.5},
    {"16:9", 16.0 / 9}, {"5:4", 1.25}, {"7:5", 1.4}, {"2:1", 2},
};

static const char *cursor_names[] = {"nw-resize", "n-resize", "ne-resize", "e-resize", "se-resize",
                                     "s-resize", "sw-resize", "w-resize", "move"};

typedef struct {
    GtkWidget *win, *area, *ratio, *portrait, *spin[4], *lossless, *status;
    GdkPixbuf *img;
    cairo_surface_t *surf, *disp;
    double disp_s;
    int iw, ih;
    char *path;
    gboolean can_lossless;
    int fw, fh, mcu_w, mcu_h, orient;
    double x0, y0, x1, y1;          /* crop rectangle, image coordinates, x0 < x1 */
    int drag;
    double ax, ay, ox0, oy0, ox1, oy1;
    gboolean lock;
    RetouchDone done;
    CropSaved saved;
    gpointer data;
} Crop;

/* ---------- geometry ---------- */

static double view_scale(Crop *c)
{
    int aw = gtk_widget_get_allocated_width(c->area), ah = gtk_widget_get_allocated_height(c->area);
    double s = MIN((aw - 40.0) / c->iw, (ah - 40.0) / c->ih);
    return CLAMP(s, 0.01, 4.0);
}

static void origin(Crop *c, double *ox, double *oy)
{
    double s = view_scale(c);
    *ox = floor((gtk_widget_get_allocated_width(c->area) - c->iw * s) / 2);
    *oy = floor((gtk_widget_get_allocated_height(c->area) - c->ih * s) / 2);
}

static double current_ratio(Crop *c)
{
    double r = ratios[MAX(0, gtk_combo_box_get_active(GTK_COMBO_BOX(c->ratio)))].ratio;
    if (r < 0)
        r = (double)c->iw / c->ih;
    if (r > 0 && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(c->portrait)) == (r > 1))
        r = 1 / r;   /* the toggle picks the orientation of the ratio */
    return r;
}

static gboolean lossless_on(Crop *c)
{
    return c->can_lossless && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(c->lossless));
}

/* EXIF orientation: the file is stored unrotated, the board shows it rotated. */
static void disp_to_file(Crop *c, double x, double y, double *fx, double *fy)
{
    double W = c->fw, H = c->fh;
    switch (c->orient) {
    case 2: *fx = W - x; *fy = y; break;
    case 3: *fx = W - x; *fy = H - y; break;
    case 4: *fx = x; *fy = H - y; break;
    case 5: *fx = y; *fy = x; break;
    case 6: *fx = y; *fy = H - x; break;
    case 7: *fx = W - y; *fy = H - x; break;
    case 8: *fx = W - y; *fy = x; break;
    default: *fx = x; *fy = y; break;
    }
}

static void file_to_disp(Crop *c, double fx, double fy, double *x, double *y)
{
    double W = c->fw, H = c->fh;
    switch (c->orient) {
    case 2: *x = W - fx; *y = fy; break;
    case 3: *x = W - fx; *y = H - fy; break;
    case 4: *x = fx; *y = H - fy; break;
    case 5: *x = fy; *y = fx; break;
    case 6: *x = H - fy; *y = fx; break;
    case 7: *x = H - fy; *y = W - fx; break;
    case 8: *x = fy; *y = W - fx; break;
    default: *x = fx; *y = fy; break;
    }
}

static void file_rect(Crop *c, int *fx, int *fy, int *fw, int *fh)
{
    double ax, ay, bx, by;
    disp_to_file(c, c->x0, c->y0, &ax, &ay);
    disp_to_file(c, c->x1, c->y1, &bx, &by);
    *fx = (int)round(MIN(ax, bx));
    *fy = (int)round(MIN(ay, by));
    *fw = (int)round(MAX(ax, bx)) - *fx;
    *fh = (int)round(MAX(ay, by)) - *fy;
}

/* Lossless crops can only start on the JPEG block grid (8 or 16 px, in file
 * coordinates): move that corner out to the grid so the result is exactly
 * what will be saved. */
static void snap(Crop *c)
{
    int fx, fy, fw, fh;
    file_rect(c, &fx, &fy, &fw, &fh);
    int sx = fx / c->mcu_w * c->mcu_w, sy = fy / c->mcu_h * c->mcu_h;
    double ax, ay, bx, by;
    file_to_disp(c, sx, sy, &ax, &ay);
    file_to_disp(c, fx + fw, fy + fh, &bx, &by);
    c->x0 = MIN(ax, bx), c->x1 = MAX(ax, bx), c->y0 = MIN(ay, by), c->y1 = MAX(ay, by);
}

static void normalize(Crop *c)
{
    double x0 = MIN(c->x0, c->x1), x1 = MAX(c->x0, c->x1), y0 = MIN(c->y0, c->y1), y1 = MAX(c->y0, c->y1);
    c->x0 = round(CLAMP(x0, 0, c->iw - 1));
    c->y0 = round(CLAMP(y0, 0, c->ih - 1));
    c->x1 = round(CLAMP(x1, c->x0 + 1, c->iw));
    c->y1 = round(CLAMP(y1, c->y0 + 1, c->ih));
    if (lossless_on(c))
        snap(c);

    c->lock = TRUE;
    double v[4] = {c->x0, c->y0, c->x1 - c->x0, c->y1 - c->y0};
    for (int i = 0; i < 4; i++)
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(c->spin[i]), v[i]);
    c->lock = FALSE;

    char *t;
    int w = (int)(c->x1 - c->x0), h = (int)(c->y1 - c->y0);
    if (lossless_on(c))
        t = g_strdup_printf("%d × %d px (%.0f%% of the image)   |   lossless: corner aligned to the %d×%d JPEG block grid",
                            w, h, 100.0 * w * h / ((double)c->iw * c->ih), c->mcu_w, c->mcu_h);
    else
        t = g_strdup_printf("%d × %d px (%.0f%% of the image)%s", w, h, 100.0 * w * h / ((double)c->iw * c->ih),
                            c->can_lossless ? "" : "   |   saved crops are re-encoded");
    gtk_label_set_text(GTK_LABEL(c->status), t);
    g_free(t);
    gtk_widget_queue_draw(c->area);
}

/* Largest rectangle with ratio r centered on the current one and inside the image. */
static void fit_ratio(Crop *c, double r)
{
    if (r <= 0)
        return;
    double cx = (c->x0 + c->x1) / 2, cy = (c->y0 + c->y1) / 2;
    double w = c->x1 - c->x0, h = c->y1 - c->y0;
    if (w / h > r)
        w = h * r;
    else
        h = w / r;
    w = MIN(w, c->iw), h = MIN(h, c->ih);
    if (w / h > r)
        w = h * r;
    else
        h = w / r;
    cx = CLAMP(cx, w / 2, c->iw - w / 2);
    cy = CLAMP(cy, h / 2, c->ih - h / 2);
    c->x0 = cx - w / 2, c->x1 = cx + w / 2, c->y0 = cy - h / 2, c->y1 = cy + h / 2;
}

static void handle_pos(Crop *c, int i, double *x, double *y)
{
    double xs[3] = {c->x0, (c->x0 + c->x1) / 2, c->x1}, ys[3] = {c->y0, (c->y0 + c->y1) / 2, c->y1};
    static const int hx[8] = {0, 1, 2, 2, 2, 1, 0, 0}, hy[8] = {0, 0, 0, 1, 2, 2, 2, 1};
    *x = xs[hx[i]];
    *y = ys[hy[i]];
}

static int hit(Crop *c, double wx, double wy)
{
    double s = view_scale(c), ox, oy;
    origin(c, &ox, &oy);
    for (int i = 0; i < 8; i++) {
        double hx, hy;
        handle_pos(c, i, &hx, &hy);
        if (fabs(ox + hx * s - wx) <= 9 && fabs(oy + hy * s - wy) <= 9)
            return i;
    }
    double ix = (wx - ox) / s, iy = (wy - oy) / s;
    if (ix > c->x0 && ix < c->x1 && iy > c->y0 && iy < c->y1)
        return H_MOVE;
    return H_NEW;
}

/* ---------- drawing ---------- */

static gboolean on_draw(GtkWidget *w, cairo_t *cr, Crop *c)
{
    int aw = gtk_widget_get_allocated_width(w), ah = gtk_widget_get_allocated_height(w);
    cairo_set_source_rgb(cr, 0.16, 0.16, 0.17);
    cairo_paint(cr);
    double s = view_scale(c), ox, oy;
    origin(c, &ox, &oy);

    if (!c->disp || fabs(c->disp_s - s) > 1e-9) {
        if (c->disp)
            cairo_surface_destroy(c->disp);
        c->disp = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, MAX(1, (int)ceil(c->iw * s)),
                                             MAX(1, (int)ceil(c->ih * s)));
        cairo_t *dc = cairo_create(c->disp);
        cairo_scale(dc, s, s);
        cairo_set_source_surface(dc, c->surf, 0, 0);
        cairo_pattern_set_filter(cairo_get_source(dc), CAIRO_FILTER_GOOD);
        cairo_paint(dc);
        cairo_destroy(dc);
        c->disp_s = s;
    }
    cairo_set_source_surface(cr, c->disp, ox, oy);
    cairo_paint(cr);

    double rx = ox + c->x0 * s, ry = oy + c->y0 * s, rw = (c->x1 - c->x0) * s, rh = (c->y1 - c->y0) * s;
    cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
    cairo_rectangle(cr, ox, oy, c->iw * s, c->ih * s);
    cairo_rectangle(cr, rx, ry, rw, rh);
    cairo_set_source_rgba(cr, 0, 0, 0, 0.6);
    cairo_fill(cr);

    cairo_set_line_width(cr, 1);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.45);
    for (int i = 1; i <= 2; i++) {
        cairo_move_to(cr, floor(rx + rw * i / 3) + 0.5, ry);
        cairo_line_to(cr, floor(rx + rw * i / 3) + 0.5, ry + rh);
        cairo_move_to(cr, rx, floor(ry + rh * i / 3) + 0.5);
        cairo_line_to(cr, rx + rw, floor(ry + rh * i / 3) + 0.5);
    }
    cairo_stroke(cr);
    cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_rectangle(cr, floor(rx) + 0.5, floor(ry) + 0.5, floor(rw), floor(rh));
    cairo_stroke(cr);
    for (int i = 0; i < 8; i++) {
        double hx, hy;
        handle_pos(c, i, &hx, &hy);
        cairo_rectangle(cr, floor(ox + hx * s) - 4.5, floor(oy + hy * s) - 4.5, 9, 9);
        cairo_set_source_rgb(cr, 1, 1, 1);
        cairo_fill_preserve(cr);
        cairo_set_source_rgb(cr, 0, 0, 0);
        cairo_stroke(cr);
    }

    char *t = g_strdup_printf("%d × %d", (int)(c->x1 - c->x0), (int)(c->y1 - c->y0));
    PangoLayout *l = gtk_widget_create_pango_layout(w, t);
    int tw, th;
    pango_layout_get_pixel_size(l, &tw, &th);
    double lx = CLAMP(rx + rw / 2 - tw / 2 - 6, 0, aw - tw - 12), ly = CLAMP(ry + rh / 2 - th / 2 - 4, 0, ah - th - 8);
    cairo_set_source_rgba(cr, 0, 0, 0, 0.6);
    cairo_rectangle(cr, lx, ly, tw + 12, th + 8);
    cairo_fill(cr);
    cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_move_to(cr, lx + 6, ly + 4);
    pango_cairo_show_layout(cr, l);
    g_object_unref(l);
    g_free(t);
    return TRUE;
}

/* ---------- mouse ---------- */

static void set_cursor(Crop *c, int h)
{
    GdkWindow *gw = gtk_widget_get_window(c->area);
    const char *name = h >= 0 && h <= H_MOVE ? cursor_names[h] : "crosshair";
    GdkCursor *cur = gdk_cursor_new_from_name(gdk_window_get_display(gw), name);
    gdk_window_set_cursor(gw, cur);
    if (cur)
        g_object_unref(cur);
}

static gboolean on_press(GtkWidget *w, GdkEventButton *e, Crop *c)
{
    if (e->button != 1 || e->type != GDK_BUTTON_PRESS)
        return TRUE;
    double s = view_scale(c), ox, oy;
    origin(c, &ox, &oy);
    c->drag = hit(c, e->x, e->y);
    c->ax = CLAMP((e->x - ox) / s, 0, c->iw);
    c->ay = CLAMP((e->y - oy) / s, 0, c->ih);
    c->ox0 = c->x0, c->oy0 = c->y0, c->ox1 = c->x1, c->oy1 = c->y1;
    return TRUE;
}

/* Sets one corner while the opposite one (fx, fy) stays fixed, honouring the ratio. */
static void drag_corner(Crop *c, double fx, double fy, double mx, double my, double r)
{
    double w = fabs(mx - fx), h = fabs(my - fy);
    if (r > 0) {
        if (w / MAX(h, 1e-6) > r)
            w = h * r;
        else
            h = w / r;
        double maxw = mx >= fx ? c->iw - fx : fx, maxh = my >= fy ? c->ih - fy : fy;
        double k = MIN(1.0, MIN(maxw / MAX(w, 1e-6), maxh / MAX(h, 1e-6)));
        w *= k, h *= k;
    }
    double x = mx >= fx ? fx + w : fx - w, y = my >= fy ? fy + h : fy - h;
    c->x0 = MIN(fx, x), c->x1 = MAX(fx, x), c->y0 = MIN(fy, y), c->y1 = MAX(fy, y);
}

static gboolean on_motion(GtkWidget *w, GdkEventMotion *e, Crop *c)
{
    double s = view_scale(c), ox, oy;
    origin(c, &ox, &oy);
    if (c->drag == H_NONE) {
        set_cursor(c, hit(c, e->x, e->y));
        return TRUE;
    }
    double mx = CLAMP((e->x - ox) / s, 0, c->iw), my = CLAMP((e->y - oy) / s, 0, c->ih);
    double r = current_ratio(c);
    double ccx = (c->ox0 + c->ox1) / 2, ccy = (c->oy0 + c->oy1) / 2;
    switch (c->drag) {
    case H_NEW: drag_corner(c, c->ax, c->ay, mx, my, r); break;
    case H_MOVE: {
        double dw = c->ox1 - c->ox0, dh = c->oy1 - c->oy0;
        double nx = CLAMP(c->ox0 + mx - c->ax, 0, c->iw - dw), ny = CLAMP(c->oy0 + my - c->ay, 0, c->ih - dh);
        c->x0 = nx, c->y0 = ny, c->x1 = nx + dw, c->y1 = ny + dh;
        break;
    }
    case 0: drag_corner(c, c->ox1, c->oy1, mx, my, r); break;
    case 2: drag_corner(c, c->ox0, c->oy1, mx, my, r); break;
    case 4: drag_corner(c, c->ox0, c->oy0, mx, my, r); break;
    case 6: drag_corner(c, c->ox1, c->oy0, mx, my, r); break;
    case 1: case 5: {   /* top / bottom edge: height changes, width follows the ratio */
        double fy = c->drag == 1 ? c->oy1 : c->oy0, h = fabs(my - fy);
        double hw = r > 0 ? MIN(h * r, 2 * MIN(ccx, c->iw - ccx)) / 2 : (c->ox1 - c->ox0) / 2;
        if (r > 0)
            h = hw * 2 / r;
        double y = my >= fy ? fy + h : fy - h;
        c->y0 = MIN(fy, y), c->y1 = MAX(fy, y);
        c->x0 = r > 0 ? ccx - hw : c->ox0, c->x1 = r > 0 ? ccx + hw : c->ox1;
        break;
    }
    case 3: case 7: {   /* left / right edge */
        double fx = c->drag == 7 ? c->ox1 : c->ox0, wd = fabs(mx - fx);
        double hh = r > 0 ? MIN(wd / r, 2 * MIN(ccy, c->ih - ccy)) / 2 : (c->oy1 - c->oy0) / 2;
        if (r > 0)
            wd = hh * 2 * r;
        double x = mx >= fx ? fx + wd : fx - wd;
        c->x0 = MIN(fx, x), c->x1 = MAX(fx, x);
        c->y0 = r > 0 ? ccy - hh : c->oy0, c->y1 = r > 0 ? ccy + hh : c->oy1;
        break;
    }
    }
    normalize(c);
    return TRUE;
}

static gboolean on_release(GtkWidget *w, GdkEventButton *e, Crop *c)
{
    if (c->drag == H_NEW && c->x1 - c->x0 < 4 && c->y1 - c->y0 < 4) {
        c->x0 = c->ox0, c->y0 = c->oy0, c->x1 = c->ox1, c->y1 = c->oy1;   /* a plain click keeps the crop */
        normalize(c);
    }
    c->drag = H_NONE;
    return TRUE;
}

/* ---------- controls ---------- */

static void on_ratio(GtkWidget *w, Crop *c)
{
    fit_ratio(c, current_ratio(c));
    normalize(c);
}

static void on_lossless(GtkToggleButton *b, Crop *c)
{
    normalize(c);
}

static void on_spin(GtkSpinButton *sb, Crop *c)
{
    if (c->lock)
        return;
    double v[4];
    for (int i = 0; i < 4; i++)
        v[i] = gtk_spin_button_get_value(GTK_SPIN_BUTTON(c->spin[i]));
    double r = current_ratio(c);
    if (r > 0 && sb == GTK_SPIN_BUTTON(c->spin[2]))
        v[3] = v[2] / r;
    else if (r > 0 && sb == GTK_SPIN_BUTTON(c->spin[3]))
        v[2] = v[3] * r;
    c->x0 = v[0], c->y0 = v[1], c->x1 = v[0] + v[2], c->y1 = v[1] + v[3];
    normalize(c);
}

static void on_reset(GtkButton *b, Crop *c)
{
    c->x0 = c->y0 = 0, c->x1 = c->iw, c->y1 = c->ih;
    fit_ratio(c, current_ratio(c));
    normalize(c);
}

static GdkPixbuf *cropped(Crop *c)
{
    GdkPixbuf *sub = gdk_pixbuf_new_subpixbuf(c->img, (int)c->x0, (int)c->y0, (int)(c->x1 - c->x0),
                                              (int)(c->y1 - c->y0));
    GdkPixbuf *out = gdk_pixbuf_copy(sub);
    g_object_unref(sub);
    return out;
}

static void on_crop(GtkButton *b, Crop *c)
{
    if (c->done)
        c->done(cropped(c), c->data);
    gtk_widget_destroy(c->win);
}

static gboolean is_jpeg_name(const char *p)
{
    const char *d = strrchr(p, '.');
    return d && (!g_ascii_strcasecmp(d, ".jpg") || !g_ascii_strcasecmp(d, ".jpeg") || !g_ascii_strcasecmp(d, ".jpe"));
}

static void on_save(GtkButton *b, Crop *c)
{
    GtkWidget *d = gtk_file_chooser_dialog_new("Save Cropped Image", GTK_WINDOW(c->win), GTK_FILE_CHOOSER_ACTION_SAVE,
                                               "_Cancel", GTK_RESPONSE_CANCEL, "_Save", GTK_RESPONSE_ACCEPT, NULL);
    GtkFileChooser *fc = GTK_FILE_CHOOSER(d);
    gtk_file_chooser_set_do_overwrite_confirmation(fc, TRUE);
    if (c->path) {
        char *dir = g_path_get_dirname(c->path), *base = g_path_get_basename(c->path);
        char *dot = strrchr(base, '.');
        char *name = dot ? g_strdup_printf("%.*s_crop%s", (int)(dot - base), base, dot) : g_strconcat(base, "_crop.jpg", NULL);
        gtk_file_chooser_set_current_folder(fc, dir);
        gtk_file_chooser_set_current_name(fc, name);
        g_free(name);
        g_free(dir);
        g_free(base);
    }
    char *dst = NULL;
    if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT)
        dst = gtk_file_chooser_get_filename(fc);
    gtk_widget_destroy(d);
    if (!dst)
        return;

    GError *e = NULL;
    gboolean ok, lossless = lossless_on(c) && is_jpeg_name(dst);
    if (lossless) {
        int fx, fy, fw, fh;
        file_rect(c, &fx, &fy, &fw, &fh);
        ok = jpeg_lossless_crop(c->path, dst, fx, fy, fw, fh, &e);
    } else {
        GdkPixbuf *pb = cropped(c);
        ok = save_pixbuf(pb, dst, jpeg_quality_for(c->path), c->path, &e);
        if (ok && c->path && is_jpeg_name(c->path) && is_jpeg_name(dst) && !path_same(c->path, dst))
            meta_copy_exif(c->path, dst, gdk_pixbuf_get_width(pb), gdk_pixbuf_get_height(pb));
        g_object_unref(pb);
    }
    if (!ok) {
        msg(GTK_WINDOW(c->win), GTK_MESSAGE_ERROR, "Could not save the crop:\n%s", e ? e->message : "unknown error");
        g_clear_error(&e);
        g_free(dst);
        return;
    }
    char *base = g_filename_display_basename(dst);
    msg(GTK_WINDOW(c->win), GTK_MESSAGE_INFO, "Saved “%s” (%d × %d)%s.", base, (int)(c->x1 - c->x0),
        (int)(c->y1 - c->y0), lossless ? " losslessly: the JPEG data was not recompressed" : "");
    g_free(base);
    if (c->saved)
        c->saved(dst, c->data);
    g_free(dst);
    gtk_widget_destroy(c->win);
}

static void on_cancel(GtkButton *b, Crop *c)
{
    gtk_widget_destroy(c->win);
}

static gboolean on_key(GtkWidget *w, GdkEventKey *e, Crop *c)
{
    GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(c->win));
    if (focus && GTK_IS_ENTRY(focus) && e->keyval != GDK_KEY_Escape)
        return FALSE;
    double step = e->state & GDK_SHIFT_MASK ? 10 : 1, dx = 0, dy = 0;
    switch (e->keyval) {
    case GDK_KEY_Escape: gtk_widget_destroy(c->win); return TRUE;
    case GDK_KEY_Return: case GDK_KEY_KP_Enter: on_crop(NULL, c); return TRUE;
    case GDK_KEY_Left: dx = -step; break;
    case GDK_KEY_Right: dx = step; break;
    case GDK_KEY_Up: dy = -step; break;
    case GDK_KEY_Down: dy = step; break;
    default: return FALSE;
    }
    double w0 = c->x1 - c->x0, h0 = c->y1 - c->y0;
    c->x0 = CLAMP(c->x0 + dx, 0, c->iw - w0), c->y0 = CLAMP(c->y0 + dy, 0, c->ih - h0);
    c->x1 = c->x0 + w0, c->y1 = c->y0 + h0;
    normalize(c);
    return TRUE;
}

static void on_size(GtkWidget *w, GdkRectangle *a, Crop *c)
{
    gtk_widget_queue_draw(w);
}

static void on_destroy(GtkWidget *w, Crop *c)
{
    g_object_unref(c->img);
    cairo_surface_destroy(c->surf);
    if (c->disp)
        cairo_surface_destroy(c->disp);
    g_free(c->path);
    g_free(c);
}

/* ---------- window ---------- */

void crop_open(GtkWindow *parent, GdkPixbuf *img, const char *path, gboolean modified, const int *init_rect,
               RetouchDone done, CropSaved saved, gpointer data)
{
    Crop *c = g_new0(Crop, 1);
    c->img = g_object_ref(img);
    c->iw = gdk_pixbuf_get_width(img);
    c->ih = gdk_pixbuf_get_height(img);
    c->surf = pixbuf_to_surface(img);
    c->path = g_strdup(path);
    c->done = done;
    c->saved = saved;
    c->data = data;
    c->drag = H_NONE;

    /* lossless needs the untouched file, and its (rotated) size must match what is shown */
    if (path && !modified && is_jpeg_name(path) && jpeg_crop_info(path, &c->fw, &c->fh, &c->mcu_w, &c->mcu_h)) {
        c->orient = meta_orientation(path);
        gboolean swap = c->orient >= 5;
        c->can_lossless = (swap ? c->fh : c->fw) == c->iw && (swap ? c->fw : c->fh) == c->ih;
    }

    c->win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(c->win), "Crop Board – " APP_NAME);
    gtk_window_set_transient_for(GTK_WINDOW(c->win), parent);
    gtk_window_set_modal(GTK_WINDOW(c->win), TRUE);
    gtk_window_set_destroy_with_parent(GTK_WINDOW(c->win), TRUE);
    gtk_window_set_default_size(GTK_WINDOW(c->win), 1200, 820);

    GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(top), 6);
    gtk_box_pack_start(GTK_BOX(top), gtk_label_new("Aspect ratio:"), FALSE, FALSE, 0);
    c->ratio = gtk_combo_box_text_new();
    for (gsize i = 0; i < G_N_ELEMENTS(ratios); i++)
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(c->ratio), ratios[i].name);
    gtk_combo_box_set_active(GTK_COMBO_BOX(c->ratio), 0);
    gtk_box_pack_start(GTK_BOX(top), c->ratio, FALSE, FALSE, 0);
    c->portrait = gtk_check_button_new_with_label("Portrait");
    gtk_widget_set_tooltip_text(c->portrait, "Use the ratio in portrait (taller than wide) orientation");
    gtk_box_pack_start(GTK_BOX(top), c->portrait, FALSE, FALSE, 0);
    const char *names[4] = {"X", "Y", "W", "H"};
    int maxv[4] = {c->iw, c->ih, c->iw, c->ih};
    for (int i = 0; i < 4; i++) {
        gtk_box_pack_start(GTK_BOX(top), gtk_label_new(names[i]), FALSE, FALSE, i == 0 ? 12 : 2);
        c->spin[i] = gtk_spin_button_new_with_range(i < 2 ? 0 : 1, maxv[i], 1);
        gtk_entry_set_width_chars(GTK_ENTRY(c->spin[i]), 5);
        gtk_box_pack_start(GTK_BOX(top), c->spin[i], FALSE, FALSE, 0);
    }
    c->lossless = gtk_check_button_new_with_label("Lossless JPEG");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(c->lossless), c->can_lossless);
    gtk_widget_set_sensitive(c->lossless, c->can_lossless);
    gtk_widget_set_tooltip_text(c->lossless, c->can_lossless
        ? "Save without recompressing: the crop corner snaps to the JPEG block grid"
        : "Only available for an unmodified JPEG file");
    gtk_box_pack_start(GTK_BOX(top), c->lossless, FALSE, FALSE, 12);

    c->area = gtk_drawing_area_new();
    gtk_widget_set_hexpand(c->area, TRUE);
    gtk_widget_set_vexpand(c->area, TRUE);
    gtk_widget_add_events(c->area, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK);

    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(bar), 6);
    c->status = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(c->status), 0);
    gtk_label_set_ellipsize(GTK_LABEL(c->status), PANGO_ELLIPSIZE_END);
    gtk_box_pack_start(GTK_BOX(bar), c->status, TRUE, TRUE, 0);
    GtkWidget *reset = gtk_button_new_with_mnemonic("_Reset");
    GtkWidget *cancel = gtk_button_new_with_mnemonic("_Cancel");
    GtkWidget *save = gtk_button_new_with_mnemonic("_Save Cropped As…");
    GtkWidget *crop = gtk_button_new_with_mnemonic("C_rop");
    gtk_style_context_add_class(gtk_widget_get_style_context(crop), "suggested-action");
    gtk_widget_set_tooltip_text(crop, "Crop the image in the viewer (Enter); save it from there or undo with Ctrl+Z");
    gtk_widget_set_tooltip_text(save, "Write the cropped area to a new file, leaving the original untouched");
    gtk_box_pack_start(GTK_BOX(bar), reset, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), cancel, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), save, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), crop, FALSE, FALSE, 0);

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_pack_start(GTK_BOX(box), top, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), c->area, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(box), bar, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(c->win), box);

    if (init_rect && init_rect[2] > 1 && init_rect[3] > 1) {
        c->x0 = init_rect[0], c->y0 = init_rect[1];
        c->x1 = init_rect[0] + init_rect[2], c->y1 = init_rect[1] + init_rect[3];
    } else {
        c->x0 = c->iw * 0.1, c->y0 = c->ih * 0.1, c->x1 = c->iw * 0.9, c->y1 = c->ih * 0.9;
    }
    normalize(c);

    g_signal_connect(c->area, "draw", G_CALLBACK(on_draw), c);
    g_signal_connect(c->area, "button-press-event", G_CALLBACK(on_press), c);
    g_signal_connect(c->area, "motion-notify-event", G_CALLBACK(on_motion), c);
    g_signal_connect(c->area, "button-release-event", G_CALLBACK(on_release), c);
    g_signal_connect(c->area, "size-allocate", G_CALLBACK(on_size), c);
    g_signal_connect(c->ratio, "changed", G_CALLBACK(on_ratio), c);
    g_signal_connect(c->portrait, "toggled", G_CALLBACK(on_ratio), c);
    g_signal_connect(c->lossless, "toggled", G_CALLBACK(on_lossless), c);
    for (int i = 0; i < 4; i++)
        g_signal_connect(c->spin[i], "value-changed", G_CALLBACK(on_spin), c);
    g_signal_connect(reset, "clicked", G_CALLBACK(on_reset), c);
    g_signal_connect(cancel, "clicked", G_CALLBACK(on_cancel), c);
    g_signal_connect(save, "clicked", G_CALLBACK(on_save), c);
    g_signal_connect(crop, "clicked", G_CALLBACK(on_crop), c);
    g_signal_connect(c->win, "key-press-event", G_CALLBACK(on_key), c);
    g_signal_connect(c->win, "destroy", G_CALLBACK(on_destroy), c);
    gtk_widget_show_all(c->win);
    gtk_widget_grab_focus(c->area);
}
