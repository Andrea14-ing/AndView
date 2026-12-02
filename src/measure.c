/* measure.c - measure board: distances on the image, scaled by the camera sensor size, the
 * pixel pitch or a reference length drawn on the image. Based on MisuraImmagineGUI.py
 * (Ing. Andrea Ancillao), extended: one isotropic scale that survives in-camera aspect crops,
 * portrait images, optical magnification, many editable measurements, zoom with a loupe,
 * sensor size from EXIF, CSV export and drawing the measurements on the image. */
#include "common.h"
#include <libexif/exif-data.h>
#include <math.h>
#include <string.h>

typedef struct { const char *name; double w, h; } Sensor;

/* nominal sizes in mm; the "1/x inch" types vary a little between sensor models */
static const Sensor sensors[] = {
    {"Custom", 0, 0},
    {"1/3.2\" (phones)", 4.54, 3.42},
    {"1/3\"", 4.80, 3.60},
    {"1/2.7\"", 5.37, 4.04},
    {"1/2.5\"", 5.76, 4.29},
    {"1/2.3\" (compacts, action cameras)", 6.17, 4.55},
    {"1/2\"", 6.40, 4.80},
    {"1/1.8\"", 7.18, 5.32},
    {"1/1.7\"", 7.60, 5.70},
    {"2/3\"", 8.80, 6.60},
    {"1/1.2\" (machine vision)", 11.25, 7.03},
    {"1\"", 13.20, 8.80},
    {"Four Thirds / Micro 4/3", 17.30, 13.00},
    {"APS-C Canon", 22.30, 14.90},
    {"APS-C (Nikon, Sony, Fujifilm, Pentax)", 23.50, 15.60},
    {"Super 35 (cinema)", 24.89, 18.66},
    {"APS-H", 27.90, 18.60},
    {"Full frame (35 mm)", 36.00, 24.00},
    {"Medium format 44 × 33", 43.80, 32.90},
    {"Medium format 54 × 40", 53.40, 40.00},
};
#define N_SENSORS ((int)G_N_ELEMENTS(sensors))

static const char *unit_names[] = {"µm", "mm", "cm", "m", "in"};
static const double unit_mm[] = {0.001, 1, 10, 1000, 25.4};
enum { SCALE_SENSOR, SCALE_PITCH, SCALE_REFERENCE };

typedef struct { double x0, y0, x1, y1; int id; } Meas;
enum { ST_IDLE, ST_DRAW, ST_MOVE, ST_PAN, ST_PENDING };

typedef struct {
    GtkWidget *win, *area, *status, *mode, *preset, *sw, *sh, *exif_btn, *pitch, *mag, *unit;
    GtkWidget *known, *known_unit, *use_ref, *ref_info, *scale_info;
    GtkWidget *sensor_box, *pitch_box, *ref_box, *mag_row;
    GtkWidget *tree, *del, *clear, *copy, *csv, *draw_btn, *mtitle;
    GtkListStore *store;
    GdkPixbuf *img;
    cairo_surface_t *surf;
    char *path;
    int iw, ih;
    double exif_w, exif_h;     /* sensor size estimated from EXIF, 0 if none */
    char *exif_how;
    GArray *m;                 /* Meas */
    int sel, next_id, ref_id;  /* selected index, ids; ref_id: the reference measurement (0 none) */
    double known_mm;
    int state, drag_end;       /* endpoint being moved: 0 or 1 */
    double s, ox, oy;          /* view: screen = o + image * s */
    gboolean fit, lock;
    double px, py, mx, my;     /* pan start, last pointer (screen) */
    gboolean pointer_in;
    RetouchDone done;
    gpointer data;
} Msr;

/* ---------- scale ---------- */

static int unit_idx(Msr *b)
{
    return CLAMP(gtk_combo_box_get_active(GTK_COMBO_BOX(b->unit)), 0, (int)G_N_ELEMENTS(unit_names) - 1);
}

static int scale_mode(Msr *b)
{
    return CLAMP(gtk_combo_box_get_active(GTK_COMBO_BOX(b->mode)), 0, 2);
}

static Meas *meas(Msr *b, int i)
{
    return &g_array_index(b->m, Meas, i);
}

static int find_id(Msr *b, int id)
{
    for (guint i = 0; i < b->m->len; i++)
        if (meas(b, i)->id == id)
            return i;
    return -1;
}

static double length_px(const Meas *m)
{
    return hypot(m->x1 - m->x0, m->y1 - m->y0);
}

/* Sensor scale: the sensor is turned to the image orientation, and since an in-camera
 * aspect mode (16:9, 4:3, 1:1 ...) crops the frame, only the side that still spans the
 * whole sensor gives the pixel size: it is the smaller of the two ratios. *aniso tells
 * how much the two disagree. */
static double sensor_pitch(Msr *b, double *aniso, gboolean *turned)
{
    double sw = gtk_spin_button_get_value(GTK_SPIN_BUTTON(b->sw));
    double sh = gtk_spin_button_get_value(GTK_SPIN_BUTTON(b->sh));
    *turned = (b->iw >= b->ih) != (sw >= sh);
    if (*turned) {
        double t = sw;
        sw = sh, sh = t;
    }
    double px = sw / b->iw, py = sh / b->ih;
    *aniso = MAX(px, py) / MIN(px, py) - 1;
    return MIN(px, py);
}

/* Size of one image pixel on the measured object, in mm; 0 while not calibrated. */
static double mm_per_px(Msr *b)
{
    double aniso, mag = gtk_spin_button_get_value(GTK_SPIN_BUTTON(b->mag));
    gboolean turned;
    switch (scale_mode(b)) {
    case SCALE_SENSOR:
        return sensor_pitch(b, &aniso, &turned) / mag;
    case SCALE_PITCH:
        return gtk_spin_button_get_value(GTK_SPIN_BUTTON(b->pitch)) / 1000.0 / mag;
    default: {
        int i = find_id(b, b->ref_id);
        double l = i >= 0 ? length_px(meas(b, i)) : 0;
        return l > 0 && b->known_mm > 0 ? b->known_mm / l : 0;
    }
    }
}

/* a length in mm in the chosen unit, with a sensible number of decimals */
static char *fmt_len(Msr *b, double mm, gboolean with_unit)
{
    int u = unit_idx(b);
    double v = mm / unit_mm[u], a = fabs(v);
    int dg = a > 0 ? CLAMP(3 - (int)floor(log10(a)), 0, 8) : 0;   /* 4 significant digits */
    return with_unit ? g_strdup_printf("%.*f %s", dg, v, unit_names[u]) : g_strdup_printf("%.*f", dg, v);
}

/* ---------- EXIF ---------- */

static double rational(ExifData *ed, ExifTag tag)
{
    ExifEntry *e = exif_content_get_entry(ed->ifd[EXIF_IFD_EXIF], tag);
    if (!e || !e->components)
        return 0;
    ExifByteOrder bo = exif_data_get_byte_order(ed);
    if (e->format == EXIF_FORMAT_RATIONAL) {
        ExifRational r = exif_get_rational(e->data, bo);
        return r.denominator ? (double)r.numerator / r.denominator : 0;
    }
    if (e->format == EXIF_FORMAT_SHORT)
        return exif_get_short(e->data, bo);
    if (e->format == EXIF_FORMAT_LONG)
        return exif_get_long(e->data, bo);
    return 0;
}

/* Sensor size from EXIF: the focal plane resolution (pixels per unit on the sensor) when
 * the camera writes it, else the 35 mm equivalent focal length (crop factor) with the
 * image aspect ratio. */
static void exif_sensor(Msr *b)
{
    b->exif_w = b->exif_h = 0;
    ExifData *ed = b->path ? exif_data_new_from_file(b->path) : NULL;
    if (!ed)
        return;
    double fx = rational(ed, EXIF_TAG_FOCAL_PLANE_X_RESOLUTION), fy = rational(ed, EXIF_TAG_FOCAL_PLANE_Y_RESOLUTION);
    double pw = rational(ed, EXIF_TAG_PIXEL_X_DIMENSION), ph = rational(ed, EXIF_TAG_PIXEL_Y_DIMENSION);
    int unit = (int)rational(ed, EXIF_TAG_FOCAL_PLANE_RESOLUTION_UNIT);
    double umm = unit == 3 ? 10 : unit == 4 ? 1 : unit == 5 ? 0.001 : 25.4;   /* 2 (or missing): inch */
    double w = 0, h = 0;
    if (fx > 0 && pw > 0 && ph > 0) {
        w = pw / fx * umm;
        h = ph / (fy > 0 ? fy : fx) * umm;
        b->exif_how = g_strdup("EXIF focal plane resolution");
    }
    if (!(MAX(w, h) > 1 && MAX(w, h) < 100)) {
        double f = rational(ed, EXIF_TAG_FOCAL_LENGTH), f35 = rational(ed, EXIF_TAG_FOCAL_LENGTH_IN_35MM_FILM);
        w = h = 0;
        g_clear_pointer(&b->exif_how, g_free);
        if (f > 0 && f35 > 0) {
            double crop = f35 / f, diag = 43.2666 / crop;
            double a = (double)MAX(b->iw, b->ih) / MIN(b->iw, b->ih);
            h = diag / sqrt(1 + a * a);
            w = a * h;
            b->exif_how = g_strdup_printf("EXIF 35 mm equivalent focal length (crop ×%.2f, approximate)", crop);
        }
    }
    exif_data_unref(ed);
    if (MAX(w, h) > 1 && MAX(w, h) < 100) {
        b->exif_w = MAX(w, h);
        b->exif_h = MIN(w, h);
    }
}

/* ---------- table and labels ---------- */

static void update_info(Msr *b);

static void fill_table(Msr *b)
{
    b->lock = TRUE;
    gtk_list_store_clear(b->store);
    double k = mm_per_px(b);
    for (guint i = 0; i < b->m->len; i++) {
        Meas *m = meas(b, i);
        double dx = m->x1 - m->x0, dy = m->y1 - m->y0, l = hypot(dx, dy);
        char *num = g_strdup_printf("%d%s", m->id, m->id == b->ref_id && scale_mode(b) == SCALE_REFERENCE ? " (ref)" : "");
        char *len = k > 0 ? fmt_len(b, l * k, FALSE) : g_strdup("–");
        char *sx = k > 0 ? fmt_len(b, fabs(dx) * k, FALSE) : g_strdup("–");
        char *sy = k > 0 ? fmt_len(b, fabs(dy) * k, FALSE) : g_strdup("–");
        char *spx = g_strdup_printf("%.1f", l);
        char *ang = g_strdup_printf("%.2f", atan2(-dy, dx) * 180 / G_PI + 0.0);   /* + 0.0: no "-0.00" */
        GtkTreeIter it;
        gtk_list_store_insert_with_values(b->store, &it, -1, 0, num, 1, len, 2, sx, 3, sy, 4, spx, 5, ang, -1);
        g_free(num), g_free(len), g_free(sx), g_free(sy), g_free(spx), g_free(ang);
    }
    GtkTreeSelection *ts = gtk_tree_view_get_selection(GTK_TREE_VIEW(b->tree));
    if (b->sel >= 0 && b->sel < (int)b->m->len) {
        GtkTreePath *p = gtk_tree_path_new_from_indices(b->sel, -1);
        gtk_tree_selection_select_path(ts, p);
        gtk_tree_view_scroll_to_cell(GTK_TREE_VIEW(b->tree), p, NULL, FALSE, 0, 0);
        gtk_tree_path_free(p);
    }
    b->lock = FALSE;
    gboolean any = b->m->len > 0;
    gtk_widget_set_sensitive(b->del, b->sel >= 0);
    gtk_widget_set_sensitive(b->clear, any);
    gtk_widget_set_sensitive(b->copy, any);
    gtk_widget_set_sensitive(b->csv, any);
    gtk_widget_set_sensitive(b->draw_btn, any);
    gtk_widget_set_sensitive(b->use_ref, b->sel >= 0);
}

static void set_column_titles(Msr *b)
{
    const char *u = unit_names[unit_idx(b)];
    char *t = g_markup_printf_escaped("<b>Measurements</b> (lengths in %s)", u);
    gtk_label_set_markup(GTK_LABEL(b->mtitle), t);
    g_free(t);
    gtk_label_set_text(GTK_LABEL(b->known_unit), u);
}

static void update_info(Msr *b)
{
    int mode = scale_mode(b);
    gtk_widget_set_visible(b->sensor_box, mode == SCALE_SENSOR);
    gtk_widget_set_visible(b->pitch_box, mode == SCALE_PITCH);
    gtk_widget_set_visible(b->ref_box, mode == SCALE_REFERENCE);
    gtk_widget_set_visible(b->mag_row, mode != SCALE_REFERENCE);
    set_column_titles(b);

    double k = mm_per_px(b);
    GString *g = g_string_new(NULL);
    if (k > 0) {
        char *p = fmt_len(b, k, TRUE), *fw = fmt_len(b, k * b->iw, FALSE), *fh = fmt_len(b, k * b->ih, TRUE);
        g_string_append_printf(g, "1 pixel = %s\nWhole image: %s × %s", p, fw, fh);
        g_free(p), g_free(fw), g_free(fh);
    } else {
        g_string_append(g, "Not calibrated: lengths are shown in pixels only.");
    }
    if (mode == SCALE_SENSOR) {
        double aniso;
        gboolean turned;
        double um = sensor_pitch(b, &aniso, &turned) * 1000;
        g_string_append_printf(g, "\nPixel pitch on the sensor: %.3f µm", um);
        if (turned)
            g_string_append(g, "\nThe sensor is turned to portrait to match the image.");
        if (aniso > 0.02)   /* nominal sensor sizes are only that accurate */
            g_string_append_printf(g, "\n⚠ Image and sensor proportions differ by %.1f%%: the image is cropped "
                                      "(e.g. a 16:9 or 4:3 mode) or the sensor size is wrong. The scale comes "
                                      "from the side that spans the whole sensor.", aniso * 100);
    }
    if (mode != SCALE_REFERENCE && gtk_spin_button_get_value(GTK_SPIN_BUTTON(b->mag)) == 1.0)
        g_string_append(g, "\nMagnification 1: lengths are on the sensor.");
    gtk_label_set_text(GTK_LABEL(b->scale_info), g->str);
    g_string_free(g, TRUE);

    if (mode == SCALE_REFERENCE) {
        int i = find_id(b, b->ref_id);
        char *t = i < 0 ? g_strdup("Draw a line along something of known length, type its length, then "
                                   "press Use Selected.")
                        : g_strdup_printf("Reference: measurement %d, %.1f px", b->ref_id, length_px(meas(b, i)));
        gtk_label_set_text(GTK_LABEL(b->ref_info), t);
        g_free(t);
    }
    fill_table(b);
    gtk_widget_queue_draw(b->area);
}

/* ---------- view ---------- */

static void fit_view(Msr *b)
{
    int aw = gtk_widget_get_allocated_width(b->area), ah = gtk_widget_get_allocated_height(b->area);
    b->s = MIN(1.0, MIN((aw - 20.0) / b->iw, (ah - 20.0) / b->ih));
    if (b->s <= 0)
        b->s = 0.01;
    b->ox = floor((aw - b->iw * b->s) / 2);
    b->oy = floor((ah - b->ih * b->s) / 2);
    b->fit = TRUE;
}

static void zoom_at(Msr *b, double factor, double sx, double sy)
{
    double ns = CLAMP(b->s * factor, 0.02, 64.0);
    double ix = (sx - b->ox) / b->s, iy = (sy - b->oy) / b->s;
    b->s = ns;
    b->ox = sx - ix * ns;
    b->oy = sy - iy * ns;
    b->fit = FALSE;
    gtk_widget_queue_draw(b->area);
}

static void to_img(Msr *b, double sx, double sy, double *ix, double *iy)
{
    *ix = CLAMP((sx - b->ox) / b->s, 0, b->iw);
    *iy = CLAMP((sy - b->oy) / b->s, 0, b->ih);
}

static void label_text(Msr *b, const Meas *m, char *buf, gsize n)
{
    double k = mm_per_px(b), l = length_px(m);
    char *v = k > 0 ? fmt_len(b, l * k, TRUE) : g_strdup_printf("%.1f px", l);
    g_snprintf(buf, n, "%d: %s", m->id, v);
    g_free(v);
}

/* One measurement: the line, short end ticks across it and a numbered label. scale maps
 * image to drawing coordinates, lw is the line width, fs the font size. */
static void draw_meas(Msr *b, cairo_t *cr, const Meas *m, double scale, double ox, double oy,
                      double lw, double fs, gboolean selected)
{
    double x0 = ox + m->x0 * scale, y0 = oy + m->y0 * scale, x1 = ox + m->x1 * scale, y1 = oy + m->y1 * scale;
    double l = hypot(x1 - x0, y1 - y0), nx = 0, ny = 0;
    if (l > 0)
        nx = -(y1 - y0) / l, ny = (x1 - x0) / l;
    double t = lw * 4;
    for (int pass = 0; pass < 2; pass++) {
        cairo_set_line_width(cr, pass ? lw : lw + 2);
        if (!pass)
            cairo_set_source_rgba(cr, 0, 0, 0, 0.7);
        else if (selected)
            cairo_set_source_rgb(cr, 1, 0.85, 0.1);
        else if (m->id == b->ref_id && scale_mode(b) == SCALE_REFERENCE)
            cairo_set_source_rgb(cr, 1, 0.45, 0.2);
        else
            cairo_set_source_rgb(cr, 0.25, 0.9, 1);
        cairo_move_to(cr, x0, y0);
        cairo_line_to(cr, x1, y1);
        cairo_move_to(cr, x0 - nx * t, y0 - ny * t);
        cairo_line_to(cr, x0 + nx * t, y0 + ny * t);
        cairo_move_to(cr, x1 - nx * t, y1 - ny * t);
        cairo_line_to(cr, x1 + nx * t, y1 + ny * t);
        cairo_stroke(cr);
    }
    char txt[96];
    label_text(b, m, txt, sizeof txt);
    cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(cr, fs);
    cairo_text_extents_t te;
    cairo_text_extents(cr, txt, &te);
    /* beside the middle of the line, on the side its normal points to */
    double side = ny > 0 ? -1 : 1, cx = (x0 + x1) / 2 + side * nx * (fs * 0.9), cy = (y0 + y1) / 2 + side * ny * (fs * 0.9);
    double pad = fs * 0.25;
    cairo_rectangle(cr, cx - te.width / 2 - pad, cy - te.height / 2 - pad, te.width + 2 * pad, te.height + 2 * pad);
    cairo_set_source_rgba(cr, 0, 0, 0, 0.65);
    cairo_fill(cr);
    cairo_move_to(cr, cx - te.width / 2 - te.x_bearing, cy - te.height / 2 - te.y_bearing);
    cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_show_text(cr, txt);
    cairo_new_path(cr);
}

/* Loupe: the area around the point being placed, enlarged with visible pixels and a
 * cross hair, in the corner away from the pointer. */
static void draw_loupe(Msr *b, cairo_t *cr, int aw, double ix, double iy)
{
    const double size = 180, z = MAX(8.0, b->s * 4);
    double lx = b->mx > aw - size - 30 && b->my < size + 30 ? 10 : aw - size - 10, ly = 10;
    cairo_save(cr);
    cairo_rectangle(cr, lx, ly, size, size);
    cairo_clip(cr);
    cairo_set_source_rgb(cr, 0.1, 0.1, 0.1);
    cairo_paint(cr);
    cairo_translate(cr, lx + size / 2 - ix * z, ly + size / 2 - iy * z);
    cairo_scale(cr, z, z);
    cairo_set_source_surface(cr, b->surf, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_NEAREST);
    cairo_paint(cr);
    cairo_restore(cr);
    cairo_set_line_width(cr, 1);
    cairo_set_source_rgba(cr, 1, 0.2, 0.2, 0.9);
    cairo_move_to(cr, lx + size / 2 + 0.5, ly);
    cairo_line_to(cr, lx + size / 2 + 0.5, ly + size);
    cairo_move_to(cr, lx, ly + size / 2 + 0.5);
    cairo_line_to(cr, lx + size, ly + size / 2 + 0.5);
    cairo_stroke(cr);
    cairo_rectangle(cr, lx + 0.5, ly + 0.5, size - 1, size - 1);
    cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_stroke(cr);
}

static gboolean on_draw(GtkWidget *w, cairo_t *cr, Msr *b)
{
    int aw = gtk_widget_get_allocated_width(w);
    if (b->fit)
        fit_view(b);
    cairo_set_source_rgb(cr, 0.16, 0.16, 0.17);
    cairo_paint(cr);
    cairo_save(cr);
    cairo_translate(cr, b->ox, b->oy);
    cairo_scale(cr, b->s, b->s);
    cairo_set_source_surface(cr, b->surf, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), b->s >= 4 ? CAIRO_FILTER_NEAREST : CAIRO_FILTER_GOOD);
    cairo_paint(cr);
    cairo_restore(cr);
    for (guint i = 0; i < b->m->len; i++)
        draw_meas(b, cr, meas(b, i), b->s, b->ox, b->oy, 2, 13, (int)i == b->sel);
    if (b->state == ST_DRAW || b->state == ST_MOVE || b->state == ST_PENDING) {
        Meas *m = meas(b, b->sel);
        gboolean end1 = b->state != ST_MOVE || b->drag_end == 1;
        draw_loupe(b, cr, aw, end1 ? m->x1 : m->x0, end1 ? m->y1 : m->y0);
    }
    return TRUE;
}

/* ---------- pointer ---------- */

static const char *hint = "Drag (or click two points) to measure · drag an end to adjust · Shift: 0°/45°/90° · "
                          "wheel: zoom · right drag: pan";

static void status_pointer(Msr *b, double sx, double sy)
{
    if (b->s <= 0) {   /* not laid out yet */
        gtk_label_set_text(GTK_LABEL(b->status), hint);
        return;
    }
    double ix, iy;
    to_img(b, sx, sy, &ix, &iy);
    double k = mm_per_px(b);
    char *t;
    if (b->state == ST_DRAW || b->state == ST_MOVE || b->state == ST_PENDING) {
        char lt[96];
        label_text(b, meas(b, b->sel), lt, sizeof lt);
        t = g_strdup_printf("Measurement %s%s", lt,
                            b->state == ST_PENDING ? "   – click the second point (Esc cancels)" : "");
    } else if (k > 0) {
        char *a = fmt_len(b, ix * k, FALSE), *c = fmt_len(b, iy * k, TRUE);
        t = g_strdup_printf("x %.1f  y %.1f px  (%s, %s)   %s", ix, iy, a, c, hint);
        g_free(a), g_free(c);
    } else {
        t = g_strdup_printf("x %.1f  y %.1f px   %s", ix, iy, hint);
    }
    gtk_label_set_text(GTK_LABEL(b->status), t);
    g_free(t);
}

/* Moves one end of measurement i; with Shift the line snaps to the nearest multiple of 45°. */
static void set_end(Msr *b, Meas *m, int end, double ix, double iy, gboolean snap)
{
    double ax = end ? m->x0 : m->x1, ay = end ? m->y0 : m->y1;
    if (snap) {
        double dx = ix - ax, dy = iy - ay;
        double a = round(atan2(dy, dx) / (G_PI / 4)) * (G_PI / 4), l = dx * cos(a) + dy * sin(a);
        ix = CLAMP(ax + l * cos(a), 0, b->iw);
        iy = CLAMP(ay + l * sin(a), 0, b->ih);
    }
    if (end)
        m->x1 = ix, m->y1 = iy;
    else
        m->x0 = ix, m->y0 = iy;
}

static gboolean hit_end(Msr *b, double sx, double sy, int *idx, int *end)
{
    double best = 9;
    gboolean found = FALSE;
    for (guint i = 0; i < b->m->len; i++)
        for (int e = 0; e < 2; e++) {
            Meas *m = meas(b, i);
            double d = hypot(b->ox + (e ? m->x1 : m->x0) * b->s - sx, b->oy + (e ? m->y1 : m->y0) * b->s - sy);
            if (d < best)
                best = d, *idx = i, *end = e, found = TRUE;
        }
    return found;
}

static gboolean on_press(GtkWidget *w, GdkEventButton *e, Msr *b)
{
    gtk_widget_grab_focus(w);
    if (e->type != GDK_BUTTON_PRESS)
        return TRUE;
    if (e->button == 2 || e->button == 3) {
        b->state = b->state == ST_PENDING ? ST_PENDING : ST_PAN;
        b->px = e->x, b->py = e->y;
        return TRUE;
    }
    if (e->button != 1)
        return FALSE;
    double ix, iy;
    to_img(b, e->x, e->y, &ix, &iy);
    int idx, end;
    if (b->state == ST_PENDING) {
        set_end(b, meas(b, b->sel), 1, ix, iy, e->state & GDK_SHIFT_MASK);
        b->state = ST_IDLE;
    } else if (hit_end(b, e->x, e->y, &idx, &end)) {
        b->sel = idx, b->drag_end = end, b->state = ST_MOVE;
    } else {
        Meas m = {ix, iy, ix, iy, ++b->next_id};
        g_array_append_val(b->m, m);
        b->sel = b->m->len - 1;
        b->state = ST_DRAW;
        b->px = e->x, b->py = e->y;
    }
    update_info(b);
    return TRUE;
}

static gboolean on_motion(GtkWidget *w, GdkEventMotion *e, Msr *b)
{
    b->mx = e->x, b->my = e->y;
    double ix, iy;
    to_img(b, e->x, e->y, &ix, &iy);
    gboolean snap = e->state & GDK_SHIFT_MASK;
    switch (b->state) {
    case ST_PAN:
        b->ox += e->x - b->px, b->oy += e->y - b->py;
        b->px = e->x, b->py = e->y;
        b->fit = FALSE;
        break;
    case ST_DRAW: case ST_PENDING:
        set_end(b, meas(b, b->sel), 1, ix, iy, snap);
        fill_table(b);
        if (b->state == ST_PENDING && (e->state & (GDK_BUTTON2_MASK | GDK_BUTTON3_MASK)))
            b->ox += e->x - b->px, b->oy += e->y - b->py, b->px = e->x, b->py = e->y, b->fit = FALSE;
        break;
    case ST_MOVE:
        set_end(b, meas(b, b->sel), b->drag_end, ix, iy, snap);
        fill_table(b);
        break;
    default:
        break;
    }
    status_pointer(b, e->x, e->y);
    gtk_widget_queue_draw(w);
    return TRUE;
}

static gboolean on_release(GtkWidget *w, GdkEventButton *e, Msr *b)
{
    if (b->state == ST_PAN && e->button != 1)
        b->state = ST_IDLE;
    else if (b->state == ST_DRAW && e->button == 1)
        /* a click without dragging: the second point comes with the next click */
        b->state = hypot(e->x - b->px, e->y - b->py) < 4 ? ST_PENDING : ST_IDLE;
    else if (b->state == ST_MOVE && e->button == 1)
        b->state = ST_IDLE;
    update_info(b);
    status_pointer(b, e->x, e->y);
    return TRUE;
}

static gboolean on_scroll(GtkWidget *w, GdkEventScroll *e, Msr *b)
{
    double f = 1;
    if (e->direction == GDK_SCROLL_UP)
        f = 1.25;
    else if (e->direction == GDK_SCROLL_DOWN)
        f = 0.8;
    else if (e->direction == GDK_SCROLL_SMOOTH)
        f = pow(1.25, -e->delta_y);
    zoom_at(b, f, e->x, e->y);
    return TRUE;
}

/* ---------- actions ---------- */

static void cancel_pending(Msr *b)
{
    g_array_remove_index(b->m, b->sel);
    b->sel = -1;
    b->state = ST_IDLE;
    update_info(b);
}

static void on_delete(GtkButton *bt, Msr *b)
{
    if (b->sel < 0 || b->sel >= (int)b->m->len || b->state != ST_IDLE)
        return;
    g_array_remove_index(b->m, b->sel);
    b->sel = MIN(b->sel, (int)b->m->len - 1);
    update_info(b);
}

static void on_clear(GtkButton *bt, Msr *b)
{
    g_array_set_size(b->m, 0);
    b->sel = -1;
    b->state = ST_IDLE;
    b->next_id = 0;
    b->ref_id = 0;
    update_info(b);
}

static char *scale_description(Msr *b)
{
    int mode = scale_mode(b);
    double mag = gtk_spin_button_get_value(GTK_SPIN_BUTTON(b->mag));
    if (mode == SCALE_SENSOR)
        return g_strdup_printf("sensor %.2f x %.2f mm, magnification %g", gtk_spin_button_get_value(GTK_SPIN_BUTTON(b->sw)),
                               gtk_spin_button_get_value(GTK_SPIN_BUTTON(b->sh)), mag);
    if (mode == SCALE_PITCH)
        return g_strdup_printf("pixel pitch %.3f um, magnification %g", gtk_spin_button_get_value(GTK_SPIN_BUTTON(b->pitch)), mag);
    return g_strdup_printf("reference measurement %d = %g %s", b->ref_id, b->known_mm / unit_mm[unit_idx(b)],
                           unit_names[unit_idx(b)]);
}

/* the table as text: tab separated for the clipboard, comma separated for CSV */
static char *table_text(Msr *b, char sep)
{
    GString *g = g_string_new(NULL);
    double k = mm_per_px(b);
    const char *u = unit_names[unit_idx(b)];
    char *d = scale_description(b), *base = b->path ? g_path_get_basename(b->path) : g_strdup("image");
    g_string_append_printf(g, "# %s, %d x %d px, %s, 1 px = %.6g %s\n", base, b->iw, b->ih, d,
                           k > 0 ? k / unit_mm[unit_idx(b)] : 0, u);
    g_free(d);
    g_free(base);
    g_string_append_printf(g, "#%cx0 px%cy0 px%cx1 px%cy1 px%clength px%cangle deg%clength %s%cdx %s%cdy %s\n",
                           sep, sep, sep, sep, sep, sep, sep, u, sep, u, sep, u);
    for (guint i = 0; i < b->m->len; i++) {
        Meas *m = meas(b, i);
        double dx = m->x1 - m->x0, dy = m->y1 - m->y0, l = hypot(dx, dy), f = k / unit_mm[unit_idx(b)];
        char v[7][G_ASCII_DTOSTR_BUF_SIZE];
        double vals[7] = {m->x0, m->y0, m->x1, m->y1, l, atan2(-dy, dx) * 180 / G_PI + 0.0, l * f};
        for (int j = 0; j < 7; j++)
            g_ascii_formatd(v[j], sizeof v[j], "%.4f", vals[j]);
        char ex[G_ASCII_DTOSTR_BUF_SIZE], ey[G_ASCII_DTOSTR_BUF_SIZE];
        g_ascii_formatd(ex, sizeof ex, "%.6g", fabs(dx) * f);
        g_ascii_formatd(ey, sizeof ey, "%.6g", fabs(dy) * f);
        g_ascii_formatd(v[6], sizeof v[6], "%.6g", l * f);
        g_string_append_printf(g, "%d%c%s%c%s%c%s%c%s%c%s%c%s%c%s%c%s%c%s\n", m->id, sep, v[0], sep, v[1], sep, v[2],
                               sep, v[3], sep, v[4], sep, v[5], sep, k > 0 ? v[6] : "", sep, k > 0 ? ex : "", sep,
                               k > 0 ? ey : "");
    }
    return g_string_free(g, FALSE);
}

static void on_copy(GtkButton *bt, Msr *b)
{
    char *t = table_text(b, '\t');
    gtk_clipboard_set_text(gtk_widget_get_clipboard(b->win, GDK_SELECTION_CLIPBOARD), t, -1);
    g_free(t);
    gtk_label_set_text(GTK_LABEL(b->status), "Measurements copied to the clipboard (tab separated).");
}

static void on_csv(GtkButton *bt, Msr *b)
{
    GtkWidget *fc = gtk_file_chooser_dialog_new("Save Measurements", GTK_WINDOW(b->win), GTK_FILE_CHOOSER_ACTION_SAVE,
                                                "_Cancel", GTK_RESPONSE_CANCEL, "_Save", GTK_RESPONSE_ACCEPT, NULL);
    gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(fc), TRUE);
    if (b->path) {
        char *dir = g_path_get_dirname(b->path), *base = g_path_get_basename(b->path);
        char *dot = strrchr(base, '.');
        if (dot)
            *dot = 0;
        char *name = g_strdup_printf("%s_measurements.csv", base);
        gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(fc), dir);
        gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(fc), name);
        g_free(dir), g_free(base), g_free(name);
    }
    if (gtk_dialog_run(GTK_DIALOG(fc)) == GTK_RESPONSE_ACCEPT) {
        char *f = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(fc)), *t = table_text(b, ',');
        GError *err = NULL;
        if (g_file_set_contents(f, t, -1, &err)) {
            char *m = g_strdup_printf("Saved %s", f);
            gtk_label_set_text(GTK_LABEL(b->status), m);
            g_free(m);
        } else {
            msg(GTK_WINDOW(b->win), GTK_MESSAGE_ERROR, "Cannot save the measurements: %s", err->message);
            g_error_free(err);
        }
        g_free(f);
        g_free(t);
    }
    gtk_widget_destroy(fc);
}

/* Draws the measurements into a copy of the image and hands it to the viewer. */
static void on_draw_image(GtkButton *bt, Msr *b)
{
    if (!b->m->len)
        return;
    cairo_surface_t *s = pixbuf_to_surface(b->img);
    cairo_t *cr = cairo_create(s);
    double big = MAX(b->iw, b->ih), lw = MAX(2.0, big / 900), fs = MAX(14.0, big / 70);
    for (guint i = 0; i < b->m->len; i++)
        draw_meas(b, cr, meas(b, i), 1, 0, 0, lw, fs, FALSE);
    cairo_destroy(cr);
    cairo_surface_flush(s);
    GdkPixbuf *r = gdk_pixbuf_get_from_surface(s, 0, 0, b->iw, b->ih);
    cairo_surface_destroy(s);
    if (r && !gdk_pixbuf_get_has_alpha(b->img)) {   /* keep the image's channel layout */
        GdkPixbuf *t = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, b->iw, b->ih);
        gdk_pixbuf_copy_area(r, 0, 0, b->iw, b->ih, t, 0, 0);
        g_object_unref(r);
        r = t;
    }
    if (r && b->done)
        b->done(r, b->data);
    else if (r)
        g_object_unref(r);
    gtk_widget_destroy(b->win);
}

static void on_use_ref(GtkButton *bt, Msr *b)
{
    if (b->sel < 0)
        return;
    b->ref_id = meas(b, b->sel)->id;
    b->known_mm = gtk_spin_button_get_value(GTK_SPIN_BUTTON(b->known)) * unit_mm[unit_idx(b)];
    update_info(b);
}

static void on_known(GtkSpinButton *sp, Msr *b)
{
    if (b->ref_id)
        b->known_mm = gtk_spin_button_get_value(sp) * unit_mm[unit_idx(b)];
    update_info(b);
}

static void on_unit(GtkComboBox *c, Msr *b)
{
    /* the known length keeps its meaning: shown again in the new unit */
    b->lock = TRUE;
    if (b->known_mm > 0)
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(b->known), b->known_mm / unit_mm[unit_idx(b)]);
    b->lock = FALSE;
    update_info(b);
}

static void on_preset(GtkComboBox *c, Msr *b)
{
    int i = gtk_combo_box_get_active(c);
    if (b->lock || i <= 0 || i >= N_SENSORS)
        return;
    b->lock = TRUE;
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(b->sw), sensors[i].w);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(b->sh), sensors[i].h);
    b->lock = FALSE;
    update_info(b);
}

/* the sensor size is typed: the preset list shows the matching entry or Custom */
static void on_size(GtkSpinButton *sp, Msr *b)
{
    if (b->lock)
        return;
    double w = gtk_spin_button_get_value(GTK_SPIN_BUTTON(b->sw)), h = gtk_spin_button_get_value(GTK_SPIN_BUTTON(b->sh));
    int match = 0;
    for (int i = 1; i < N_SENSORS; i++)
        if (fabs(sensors[i].w - w) < 0.005 && fabs(sensors[i].h - h) < 0.005)
            match = i;
    b->lock = TRUE;
    gtk_combo_box_set_active(GTK_COMBO_BOX(b->preset), match);
    b->lock = FALSE;
    update_info(b);
}

static void on_exif(GtkButton *bt, Msr *b)
{
    if (b->exif_w <= 0)
        return;
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(b->sw), round(b->exif_w * 100) / 100);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(b->sh), round(b->exif_h * 100) / 100);
    char *t = g_strdup_printf("Sensor %.2f × %.2f mm from the %s.", b->exif_w, b->exif_h, b->exif_how);
    gtk_label_set_text(GTK_LABEL(b->status), t);
    g_free(t);
}

static void on_option(GtkWidget *w, Msr *b)
{
    if (!b->lock)
        update_info(b);
}

static void on_tree_sel(GtkTreeSelection *ts, Msr *b)
{
    if (b->lock)
        return;
    GtkTreeModel *model;
    GtkTreeIter it;
    if (gtk_tree_selection_get_selected(ts, &model, &it)) {
        GtkTreePath *p = gtk_tree_model_get_path(model, &it);
        b->sel = gtk_tree_path_get_indices(p)[0];
        gtk_tree_path_free(p);
    } else {
        b->sel = -1;
    }
    gtk_widget_set_sensitive(b->del, b->sel >= 0);
    gtk_widget_set_sensitive(b->use_ref, b->sel >= 0);
    gtk_widget_queue_draw(b->area);
}

static gboolean on_key(GtkWidget *w, GdkEventKey *e, Msr *b)
{
    GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(b->win));
    gboolean typing = focus && GTK_IS_ENTRY(focus);
    int aw = gtk_widget_get_allocated_width(b->area), ah = gtk_widget_get_allocated_height(b->area);
    switch (e->keyval) {
    case GDK_KEY_Escape:
        if (b->state == ST_PENDING || b->state == ST_DRAW)
            cancel_pending(b);
        else
            gtk_widget_destroy(b->win);
        return TRUE;
    case GDK_KEY_Delete:
        if (typing) return FALSE;
        on_delete(NULL, b); return TRUE;
    case GDK_KEY_0:
        if (typing) return FALSE;
        b->fit = TRUE; gtk_widget_queue_draw(b->area); return TRUE;
    case GDK_KEY_1:
        if (typing) return FALSE;
        zoom_at(b, 1.0 / b->s, aw / 2.0, ah / 2.0); return TRUE;
    case GDK_KEY_plus: case GDK_KEY_KP_Add: case GDK_KEY_equal:
        if (typing) return FALSE;
        zoom_at(b, 1.25, aw / 2.0, ah / 2.0); return TRUE;
    case GDK_KEY_minus: case GDK_KEY_KP_Subtract:
        if (typing) return FALSE;
        zoom_at(b, 0.8, aw / 2.0, ah / 2.0); return TRUE;
    case GDK_KEY_c:
        if (!(e->state & GDK_CONTROL_MASK) || typing) return FALSE;
        on_copy(NULL, b); return TRUE;
    default:
        return FALSE;
    }
}

static void on_close(GtkButton *bt, Msr *b)
{
    gtk_widget_destroy(b->win);
}

static void on_destroy(GtkWidget *w, Msr *b)
{
    settings.msr_mode = scale_mode(b);
    settings.msr_preset = MAX(0, gtk_combo_box_get_active(GTK_COMBO_BOX(b->preset)));
    settings.msr_sensor_w = gtk_spin_button_get_value(GTK_SPIN_BUTTON(b->sw));
    settings.msr_sensor_h = gtk_spin_button_get_value(GTK_SPIN_BUTTON(b->sh));
    settings.msr_pitch = gtk_spin_button_get_value(GTK_SPIN_BUTTON(b->pitch));
    settings.msr_mag = gtk_spin_button_get_value(GTK_SPIN_BUTTON(b->mag));
    settings.msr_unit = unit_idx(b);
    settings_save();
    g_object_unref(b->img);
    g_object_unref(b->store);
    cairo_surface_destroy(b->surf);
    g_array_free(b->m, TRUE);
    g_free(b->path);
    g_free(b->exif_how);
    g_free(b);
}

/* ---------- window ---------- */

static GtkWidget *spin(Msr *b, double min, double max, double step, int digits, double val, GCallback cb)
{
    GtkWidget *s = gtk_spin_button_new_with_range(min, max, step);
    gtk_spin_button_set_digits(GTK_SPIN_BUTTON(s), digits);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(s), val);
    gtk_widget_set_hexpand(s, TRUE);
    g_signal_connect(s, "value-changed", cb, b);
    return s;
}

static void grid_row(GtkWidget *g, int r, const char *label, GtkWidget *w, const char *after)
{
    GtkWidget *l = gtk_label_new(label);
    gtk_widget_set_halign(l, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(g), l, 0, r, 1, 1);
    gtk_grid_attach(GTK_GRID(g), w, 1, r, 1, 1);
    if (after)
        gtk_grid_attach(GTK_GRID(g), gtk_label_new(after), 2, r, 1, 1);
}

static GtkWidget *new_grid(void)
{
    GtkWidget *g = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(g), 4);
    gtk_grid_set_column_spacing(GTK_GRID(g), 8);
    return g;
}

static GtkWidget *info_label(void)
{
    GtkWidget *l = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(l), 44);
    return l;
}

void measure_open(GtkWindow *parent, GdkPixbuf *img, const char *path, RetouchDone done, gpointer data)
{
    Msr *b = g_new0(Msr, 1);
    b->img = g_object_ref(img);
    b->iw = gdk_pixbuf_get_width(img);
    b->ih = gdk_pixbuf_get_height(img);
    b->surf = pixbuf_to_surface(img);
    b->path = g_strdup(path);
    b->m = g_array_new(FALSE, FALSE, sizeof(Meas));
    b->sel = -1;
    b->fit = TRUE;
    b->done = done;
    b->data = data;
    exif_sensor(b);

    b->win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(b->win), "Measure Board – " APP_NAME);
    gtk_window_set_transient_for(GTK_WINDOW(b->win), parent);
    gtk_window_set_modal(GTK_WINDOW(b->win), TRUE);
    gtk_window_set_destroy_with_parent(GTK_WINDOW(b->win), TRUE);
    gtk_window_set_default_size(GTK_WINDOW(b->win), 1280, 860);

    b->area = gtk_drawing_area_new();
    gtk_widget_set_hexpand(b->area, TRUE);
    gtk_widget_set_vexpand(b->area, TRUE);
    gtk_widget_add_events(b->area, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK |
                                       GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK);
    gtk_widget_set_can_focus(b->area, TRUE);

    GtkWidget *panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(panel), 8);

    /* scale */
    GtkWidget *f = gtk_frame_new(NULL), *fl = gtk_label_new(NULL);
    gtk_label_set_markup(GTK_LABEL(fl), "<b>Scale</b>");
    gtk_frame_set_label_widget(GTK_FRAME(f), fl);
    GtkWidget *sbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(sbox), 8);
    gtk_container_add(GTK_CONTAINER(f), sbox);
    gtk_box_pack_start(GTK_BOX(panel), f, FALSE, FALSE, 0);

    b->mode = gtk_combo_box_text_new();
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(b->mode), "Sensor size (image = whole sensor)");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(b->mode), "Pixel pitch");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(b->mode), "Reference length on the image");
    gtk_combo_box_set_active(GTK_COMBO_BOX(b->mode), CLAMP(settings.msr_mode, 0, 2));
    gtk_box_pack_start(GTK_BOX(sbox), b->mode, FALSE, FALSE, 0);

    b->sensor_box = new_grid();
    b->preset = gtk_combo_box_text_new();
    for (int i = 0; i < N_SENSORS; i++) {
        char *t = i ? g_strdup_printf("%s – %.2f × %.2f mm", sensors[i].name, sensors[i].w, sensors[i].h)
                    : g_strdup(sensors[i].name);
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(b->preset), t);
        g_free(t);
    }
    gtk_widget_set_tooltip_text(b->preset, "Common sensor formats (nominal sizes: the \"1/x inch\" types vary a "
                                           "little between models, check the datasheet for exact values)");
    gtk_combo_box_set_active(GTK_COMBO_BOX(b->preset), CLAMP(settings.msr_preset, 0, N_SENSORS - 1));
    gtk_grid_attach(GTK_GRID(b->sensor_box), b->preset, 0, 0, 3, 1);
    b->sw = spin(b, 0.5, 100, 0.01, 2, settings.msr_sensor_w, G_CALLBACK(on_size));
    b->sh = spin(b, 0.5, 100, 0.01, 2, settings.msr_sensor_h, G_CALLBACK(on_size));
    grid_row(b->sensor_box, 1, "Width", b->sw, "mm");
    grid_row(b->sensor_box, 2, "Height", b->sh, "mm");
    b->exif_btn = gtk_button_new_with_mnemonic("Sensor Size from _EXIF");
    if (b->exif_w > 0) {
        char *t = g_strdup_printf("%.2f × %.2f mm from the %s", b->exif_w, b->exif_h, b->exif_how);
        gtk_widget_set_tooltip_text(b->exif_btn, t);
        g_free(t);
    } else {
        gtk_widget_set_sensitive(b->exif_btn, FALSE);
        gtk_widget_set_tooltip_text(b->exif_btn, "The file has no EXIF data to estimate the sensor size");
    }
    gtk_grid_attach(GTK_GRID(b->sensor_box), b->exif_btn, 0, 3, 3, 1);
    gtk_box_pack_start(GTK_BOX(sbox), b->sensor_box, FALSE, FALSE, 0);

    b->pitch_box = new_grid();
    b->pitch = spin(b, 0.1, 100, 0.01, 3, settings.msr_pitch, G_CALLBACK(on_option));
    gtk_widget_set_tooltip_text(b->pitch, "Size of one sensor pixel (datasheet value). Valid for images at the "
                                          "sensor's full resolution, without resizing or binning");
    grid_row(b->pitch_box, 0, "Pixel pitch", b->pitch, "µm");
    gtk_box_pack_start(GTK_BOX(sbox), b->pitch_box, FALSE, FALSE, 0);

    b->ref_box = new_grid();
    b->known = spin(b, 0.0001, 1e6, 0.1, 4, 10, G_CALLBACK(on_known));
    b->known_unit = gtk_label_new("mm");
    grid_row(b->ref_box, 0, "Known length", b->known, NULL);
    gtk_grid_attach(GTK_GRID(b->ref_box), b->known_unit, 2, 0, 1, 1);
    b->use_ref = gtk_button_new_with_mnemonic("_Use Selected Measurement as Reference");
    gtk_grid_attach(GTK_GRID(b->ref_box), b->use_ref, 0, 1, 3, 1);
    b->ref_info = info_label();
    gtk_grid_attach(GTK_GRID(b->ref_box), b->ref_info, 0, 2, 3, 1);
    gtk_box_pack_start(GTK_BOX(sbox), b->ref_box, FALSE, FALSE, 0);

    GtkWidget *g2 = new_grid();
    b->mag_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    b->mag = spin(b, 0.0001, 1000, 0.01, 4, settings.msr_mag, G_CALLBACK(on_option));
    gtk_widget_set_tooltip_text(b->mag, "Optical magnification: image size on the sensor divided by the object "
                                        "size. 1 gives lengths on the sensor; e.g. 0.05 for an object 20 times "
                                        "larger than its image, 2 for a 2:1 macro lens");
    gtk_box_pack_start(GTK_BOX(b->mag_row), gtk_label_new("Magnification"), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(b->mag_row), b->mag, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(b->mag_row), gtk_label_new("×"), FALSE, FALSE, 0);
    gtk_grid_attach(GTK_GRID(g2), b->mag_row, 0, 0, 3, 1);
    b->unit = gtk_combo_box_text_new();
    for (int i = 0; i < (int)G_N_ELEMENTS(unit_names); i++)
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(b->unit), unit_names[i]);
    gtk_combo_box_set_active(GTK_COMBO_BOX(b->unit), CLAMP(settings.msr_unit, 0, (int)G_N_ELEMENTS(unit_names) - 1));
    grid_row(g2, 1, "Unit", b->unit, NULL);
    gtk_box_pack_start(GTK_BOX(sbox), g2, FALSE, FALSE, 0);
    b->scale_info = info_label();
    gtk_box_pack_start(GTK_BOX(sbox), b->scale_info, FALSE, FALSE, 0);

    /* measurements */
    f = gtk_frame_new(NULL);
    b->mtitle = gtk_label_new(NULL);
    gtk_frame_set_label_widget(GTK_FRAME(f), b->mtitle);
    GtkWidget *mbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(mbox), 8);
    gtk_container_add(GTK_CONTAINER(f), mbox);
    gtk_box_pack_start(GTK_BOX(panel), f, TRUE, TRUE, 0);
    b->store = gtk_list_store_new(6, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING,
                                  G_TYPE_STRING);
    b->tree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(b->store));
    static const char *titles[] = {"#", "Length", "Δx", "Δy", "px", "Angle °"};
    for (int c = 0; c < 6; c++) {
        GtkCellRenderer *r = gtk_cell_renderer_text_new();
        if (c)
            g_object_set(r, "xalign", 1.0, NULL);
        gtk_tree_view_append_column(GTK_TREE_VIEW(b->tree), gtk_tree_view_column_new_with_attributes(titles[c], r, "text", c, NULL));
    }
    GtkWidget *sc = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sc), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request(sc, -1, 180);
    gtk_container_add(GTK_CONTAINER(sc), b->tree);
    gtk_box_pack_start(GTK_BOX(mbox), sc, TRUE, TRUE, 0);
    GtkWidget *bb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    b->del = gtk_button_new_with_mnemonic("_Delete");
    b->clear = gtk_button_new_with_mnemonic("C_lear All");
    b->copy = gtk_button_new_with_mnemonic("C_opy");
    b->csv = gtk_button_new_with_mnemonic("_Save CSV…");
    gtk_widget_set_tooltip_text(b->copy, "Copy the table, tab separated, for a spreadsheet (Ctrl+C)");
    for (GtkWidget **w = (GtkWidget *[]){b->del, b->clear, b->copy, b->csv, NULL}; *w; w++)
        gtk_box_pack_start(GTK_BOX(bb), *w, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(mbox), bb, FALSE, FALSE, 0);

    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request(scroll, 420, -1);   /* fixed: the image does not move when the scale mode changes */
    gtk_container_add(GTK_CONTAINER(scroll), panel);
    gtk_widget_set_hexpand(scroll, FALSE);   /* the spin buttons' hexpand would otherwise widen the panel */

    GtkWidget *mid = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_box_pack_start(GTK_BOX(mid), b->area, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(mid), gtk_separator_new(GTK_ORIENTATION_VERTICAL), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(mid), scroll, FALSE, FALSE, 0);

    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(bar), 6);
    b->status = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(b->status), 0);
    gtk_label_set_ellipsize(GTK_LABEL(b->status), PANGO_ELLIPSIZE_END);
    gtk_box_pack_start(GTK_BOX(bar), b->status, TRUE, TRUE, 0);
    b->draw_btn = gtk_button_new_with_mnemonic("D_raw on Image");
    gtk_widget_set_tooltip_text(b->draw_btn, "Close the board and draw the measurements into the image (undoable)");
    GtkWidget *close = gtk_button_new_with_mnemonic("_Close");
    gtk_box_pack_start(GTK_BOX(bar), b->draw_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), close, FALSE, FALSE, 0);

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_pack_start(GTK_BOX(box), mid, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), bar, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(b->win), box);

    g_signal_connect(b->area, "draw", G_CALLBACK(on_draw), b);
    g_signal_connect(b->area, "button-press-event", G_CALLBACK(on_press), b);
    g_signal_connect(b->area, "motion-notify-event", G_CALLBACK(on_motion), b);
    g_signal_connect(b->area, "button-release-event", G_CALLBACK(on_release), b);
    g_signal_connect(b->area, "scroll-event", G_CALLBACK(on_scroll), b);
    g_signal_connect(b->mode, "changed", G_CALLBACK(on_option), b);
    g_signal_connect(b->preset, "changed", G_CALLBACK(on_preset), b);
    g_signal_connect(b->unit, "changed", G_CALLBACK(on_unit), b);
    g_signal_connect(b->exif_btn, "clicked", G_CALLBACK(on_exif), b);
    g_signal_connect(b->use_ref, "clicked", G_CALLBACK(on_use_ref), b);
    g_signal_connect(b->del, "clicked", G_CALLBACK(on_delete), b);
    g_signal_connect(b->clear, "clicked", G_CALLBACK(on_clear), b);
    g_signal_connect(b->copy, "clicked", G_CALLBACK(on_copy), b);
    g_signal_connect(b->csv, "clicked", G_CALLBACK(on_csv), b);
    g_signal_connect(b->draw_btn, "clicked", G_CALLBACK(on_draw_image), b);
    g_signal_connect(close, "clicked", G_CALLBACK(on_close), b);
    g_signal_connect(gtk_tree_view_get_selection(GTK_TREE_VIEW(b->tree)), "changed", G_CALLBACK(on_tree_sel), b);
    g_signal_connect(b->win, "key-press-event", G_CALLBACK(on_key), b);
    g_signal_connect(b->win, "destroy", G_CALLBACK(on_destroy), b);
    gtk_widget_show_all(b->win);
    update_info(b);
    status_pointer(b, 0, 0);
    gtk_widget_grab_focus(b->area);
}
