/* curves.c - interactive Curves and Levels dialogs producing per-channel lookup tables */
#include "common.h"
#include <math.h>
#include <string.h>

#define MAXPTS 16
#define GRAPH 256
#define MARGIN 12

static const char *channel_names[] = {"RGB", "Red", "Green", "Blue"};

/* Luminance histogram (index 0) plus the three channels, each normalized to 0..1. */
static void norm_histograms(GdkPixbuf *img, double out[4][256])
{
    guint h[3][256];
    img_histogram(img, h);
    for (int i = 0; i < 256; i++)
        out[0][i] = 0.2126 * h[0][i] + 0.7152 * h[1][i] + 0.0722 * h[2][i];
    for (int c = 0; c < 3; c++)
        for (int i = 0; i < 256; i++)
            out[c + 1][i] = h[c][i];
    for (int c = 0; c < 4; c++) {
        double mx = 1;
        for (int i = 1; i < 255; i++)
            mx = MAX(mx, out[c][i]);
        for (int i = 0; i < 256; i++)
            out[c][i] = MIN(1.0, out[c][i] / mx);
    }
}

static void draw_hist(cairo_t *cr, const double *h, double x, double y, double w, double hgt)
{
    cairo_move_to(cr, x, y + hgt);
    for (int i = 0; i < 256; i++)
        cairo_line_to(cr, x + i * w / 255.0, y + hgt - h[i] * hgt);
    cairo_line_to(cr, x + w, y + hgt);
    cairo_close_path(cr);
    cairo_set_source_rgba(cr, 0.6, 0.6, 0.6, 0.35);
    cairo_fill(cr);
}

static void channel_color(cairo_t *cr, int ch)
{
    static const double c[4][3] = {{0.9, 0.9, 0.9}, {0.95, 0.3, 0.3}, {0.3, 0.85, 0.3}, {0.35, 0.55, 1.0}};
    cairo_set_source_rgb(cr, c[ch][0], c[ch][1], c[ch][2]);
}

/* ---------- curves ---------- */

typedef struct { double x[MAXPTS], y[MAXPTS]; int n; } Curve;

typedef struct {
    GtkWidget *dlg, *area, *combo, *info;
    Curve cv[4];
    int ch, drag;
    double hist[4][256];
    LutPreviewFn preview;
    gpointer data;
} CurvesDlg;

static void curve_reset(Curve *c)
{
    c->n = 2;
    c->x[0] = c->y[0] = 0;
    c->x[1] = c->y[1] = 255;
}

/* Monotone cubic (Fritsch-Carlson) through the control points: no overshoot. */
static void curve_lut(const Curve *c, guchar lut[256])
{
    int n = c->n;
    double d[MAXPTS] = {0}, m[MAXPTS] = {0};
    for (int k = 0; k < n - 1; k++)
        d[k] = (c->y[k + 1] - c->y[k]) / MAX(1e-6, c->x[k + 1] - c->x[k]);
    m[0] = d[0];
    m[n - 1] = d[n - 2];
    for (int k = 1; k < n - 1; k++)
        m[k] = d[k - 1] * d[k] <= 0 ? 0 : (d[k - 1] + d[k]) / 2;
    for (int k = 0; k < n - 1; k++) {
        if (fabs(d[k]) < 1e-9) {
            m[k] = m[k + 1] = 0;
            continue;
        }
        double a = m[k] / d[k], b = m[k + 1] / d[k], s = a * a + b * b;
        if (s > 9) {
            double t = 3 / sqrt(s);
            m[k] = t * a * d[k];
            m[k + 1] = t * b * d[k];
        }
    }
    for (int i = 0; i < 256; i++) {
        double v;
        if (i <= c->x[0])
            v = c->y[0];
        else if (i >= c->x[n - 1])
            v = c->y[n - 1];
        else {
            int k = 0;
            while (k < n - 2 && i > c->x[k + 1])
                k++;
            double h = c->x[k + 1] - c->x[k], t = (i - c->x[k]) / h;
            double t2 = t * t, t3 = t2 * t;
            v = (2 * t3 - 3 * t2 + 1) * c->y[k] + (t3 - 2 * t2 + t) * h * m[k] + (-2 * t3 + 3 * t2) * c->y[k + 1] +
                (t3 - t2) * h * m[k + 1];
        }
        lut[i] = (guchar)CLAMP(v + 0.5, 0, 255);
    }
}

static void curves_combined(CurvesDlg *d, guchar out[3][256])
{
    guchar l[4][256];
    for (int c = 0; c < 4; c++)
        curve_lut(&d->cv[c], l[c]);
    for (int c = 0; c < 3; c++)
        for (int i = 0; i < 256; i++)
            out[c][i] = l[c + 1][l[0][i]];
}

static void curves_changed(CurvesDlg *d)
{
    guchar lut[3][256];
    curves_combined(d, lut);
    if (d->preview)
        d->preview(d->data, lut);
    gtk_widget_queue_draw(d->area);
}

static gboolean curves_draw(GtkWidget *w, cairo_t *cr, CurvesDlg *d)
{
    double x0 = MARGIN, y0 = MARGIN, sz = GRAPH;
    cairo_set_source_rgb(cr, 0.13, 0.13, 0.14);
    cairo_paint(cr);
    draw_hist(cr, d->hist[d->ch], x0, y0, sz, sz);
    cairo_set_line_width(cr, 1);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.15);
    for (int i = 0; i <= 4; i++) {
        cairo_move_to(cr, x0 + i * sz / 4 + 0.5, y0);
        cairo_line_to(cr, x0 + i * sz / 4 + 0.5, y0 + sz);
        cairo_move_to(cr, x0, y0 + i * sz / 4 + 0.5);
        cairo_line_to(cr, x0 + sz, y0 + i * sz / 4 + 0.5);
    }
    cairo_stroke(cr);
    double dash[] = {3, 3};
    cairo_set_dash(cr, dash, 2, 0);
    cairo_move_to(cr, x0, y0 + sz);
    cairo_line_to(cr, x0 + sz, y0);
    cairo_stroke(cr);
    cairo_set_dash(cr, NULL, 0, 0);

    guchar lut[256];
    Curve *c = &d->cv[d->ch];
    curve_lut(c, lut);
    channel_color(cr, d->ch);
    cairo_set_line_width(cr, 2);
    for (int i = 0; i < 256; i++) {
        double px = x0 + i * sz / 255.0, py = y0 + sz - lut[i] * sz / 255.0;
        if (i)
            cairo_line_to(cr, px, py);
        else
            cairo_move_to(cr, px, py);
    }
    cairo_stroke(cr);
    for (int k = 0; k < c->n; k++) {
        cairo_rectangle(cr, x0 + c->x[k] * sz / 255 - 4, y0 + sz - c->y[k] * sz / 255 - 4, 8, 8);
        if (k == d->drag)
            cairo_fill(cr);
        else
            cairo_stroke(cr);
    }
    return TRUE;
}

static void to_graph(double wx, double wy, double *x, double *y)
{
    *x = (wx - MARGIN) * 255.0 / GRAPH;
    *y = (MARGIN + GRAPH - wy) * 255.0 / GRAPH;
}

static gboolean curves_press(GtkWidget *w, GdkEventButton *e, CurvesDlg *d)
{
    Curve *c = &d->cv[d->ch];
    double x, y;
    to_graph(e->x, e->y, &x, &y);
    int hit = -1;
    for (int k = 0; k < c->n; k++)
        if (fabs(c->x[k] - x) < 8 && fabs(c->y[k] - y) < 8)
            hit = k;
    if (e->button == 3) {
        if (hit > 0 && hit < c->n - 1) {
            memmove(&c->x[hit], &c->x[hit + 1], (c->n - hit - 1) * sizeof(double));
            memmove(&c->y[hit], &c->y[hit + 1], (c->n - hit - 1) * sizeof(double));
            c->n--;
            curves_changed(d);
        }
        return TRUE;
    }
    if (hit < 0 && c->n < MAXPTS && x > 0 && x < 255) {
        int k = 0;
        while (k < c->n && c->x[k] < x)
            k++;
        if ((k > 0 && x - c->x[k - 1] < 3) || (k < c->n && c->x[k] - x < 3))
            return TRUE;
        memmove(&c->x[k + 1], &c->x[k], (c->n - k) * sizeof(double));
        memmove(&c->y[k + 1], &c->y[k], (c->n - k) * sizeof(double));
        c->x[k] = x;
        c->y[k] = CLAMP(y, 0, 255);
        c->n++;
        hit = k;
        curves_changed(d);
    }
    d->drag = hit;
    gtk_widget_queue_draw(w);
    return TRUE;
}

static gboolean curves_motion(GtkWidget *w, GdkEventMotion *e, CurvesDlg *d)
{
    double x, y;
    to_graph(e->x, e->y, &x, &y);
    if (x >= 0 && x <= 255) {
        guchar lut[256];
        curve_lut(&d->cv[d->ch], lut);
        char *t = g_strdup_printf("Input %d  →  Output %d", (int)x, lut[(int)x]);
        gtk_label_set_text(GTK_LABEL(d->info), t);
        g_free(t);
    }
    if (d->drag < 0)
        return TRUE;
    Curve *c = &d->cv[d->ch];
    int k = d->drag;
    double lo = k > 0 ? c->x[k - 1] + 1 : 0, hi = k < c->n - 1 ? c->x[k + 1] - 1 : 255;
    c->x[k] = CLAMP(x, lo, hi);
    c->y[k] = CLAMP(y, 0, 255);
    curves_changed(d);
    return TRUE;
}

static gboolean curves_release(GtkWidget *w, GdkEventButton *e, CurvesDlg *d)
{
    d->drag = -1;
    gtk_widget_queue_draw(w);
    return TRUE;
}

static void curves_channel(GtkComboBox *cb, CurvesDlg *d)
{
    d->ch = gtk_combo_box_get_active(cb);
    gtk_widget_queue_draw(d->area);
}

gboolean curves_dialog(GtkWindow *parent, GdkPixbuf *img, guchar out[3][256], LutPreviewFn preview, gpointer data)
{
    CurvesDlg d = {.preview = preview, .data = data, .drag = -1};
    for (int c = 0; c < 4; c++)
        curve_reset(&d.cv[c]);
    norm_histograms(img, d.hist);

    d.dlg = gtk_dialog_new_with_buttons("Curves", parent, GTK_DIALOG_DESTROY_WITH_PARENT,
                                        "_Reset", 1, "_Cancel", GTK_RESPONSE_CANCEL, "_OK", GTK_RESPONSE_OK, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(d.dlg), GTK_RESPONSE_OK);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(box), 10);
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_pack_start(GTK_BOX(row), gtk_label_new("Channel:"), FALSE, FALSE, 0);
    d.combo = gtk_combo_box_text_new();
    for (int c = 0; c < 4; c++)
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(d.combo), channel_names[c]);
    gtk_combo_box_set_active(GTK_COMBO_BOX(d.combo), 0);
    gtk_box_pack_start(GTK_BOX(row), d.combo, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), row, FALSE, FALSE, 0);
    d.area = gtk_drawing_area_new();
    gtk_widget_set_size_request(d.area, GRAPH + 2 * MARGIN, GRAPH + 2 * MARGIN);
    gtk_widget_add_events(d.area, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK);
    gtk_box_pack_start(GTK_BOX(box), d.area, FALSE, FALSE, 0);
    d.info = gtk_label_new("Click to add a point, drag to move it, right-click to remove it.");
    gtk_box_pack_start(GTK_BOX(box), d.info, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(d.dlg))), box, TRUE, TRUE, 0);
    g_signal_connect(d.area, "draw", G_CALLBACK(curves_draw), &d);
    g_signal_connect(d.area, "button-press-event", G_CALLBACK(curves_press), &d);
    g_signal_connect(d.area, "motion-notify-event", G_CALLBACK(curves_motion), &d);
    g_signal_connect(d.area, "button-release-event", G_CALLBACK(curves_release), &d);
    g_signal_connect(d.combo, "changed", G_CALLBACK(curves_channel), &d);
    gtk_widget_show_all(d.dlg);
    curves_changed(&d);

    int r;
    while ((r = dialog_run(GTK_DIALOG(d.dlg))) == 1) {
        curve_reset(&d.cv[d.ch]);
        curves_changed(&d);
    }
    curves_combined(&d, out);
    gtk_widget_destroy(d.dlg);
    return r == GTK_RESPONSE_OK;
}

/* ---------- levels ---------- */

enum { L_IN_BLACK, L_GAMMA, L_IN_WHITE, L_OUT_BLACK, L_OUT_WHITE, L_N };

typedef struct {
    GtkWidget *dlg, *area, *combo, *scale[L_N];
    double val[4][L_N];
    int ch;
    gboolean lock;
    double hist[4][256];
    GdkPixbuf *img;
    LutPreviewFn preview;
    gpointer data;
} LevelsDlg;

static const double level_defaults[L_N] = {0, 1.0, 255, 0, 255};

static void levels_one(const double *v, guchar lut[256])
{
    for (int i = 0; i < 256; i++) {
        double t = (i - v[L_IN_BLACK]) / MAX(1.0, v[L_IN_WHITE] - v[L_IN_BLACK]);
        t = pow(CLAMP(t, 0.0, 1.0), 1.0 / v[L_GAMMA]);
        lut[i] = (guchar)CLAMP(v[L_OUT_BLACK] + t * (v[L_OUT_WHITE] - v[L_OUT_BLACK]) + 0.5, 0, 255);
    }
}

static void levels_combined(LevelsDlg *d, guchar out[3][256])
{
    guchar l[4][256];
    for (int c = 0; c < 4; c++)
        levels_one(d->val[c], l[c]);
    for (int c = 0; c < 3; c++)
        for (int i = 0; i < 256; i++)
            out[c][i] = l[c + 1][l[0][i]];
}

static void levels_changed(LevelsDlg *d)
{
    guchar lut[3][256];
    levels_combined(d, lut);
    if (d->preview)
        d->preview(d->data, lut);
    gtk_widget_queue_draw(d->area);
}

static void levels_sync(LevelsDlg *d)
{
    d->lock = TRUE;
    for (int i = 0; i < L_N; i++)
        gtk_range_set_value(GTK_RANGE(d->scale[i]), d->val[d->ch][i]);
    d->lock = FALSE;
}

static void levels_scale(GtkRange *r, LevelsDlg *d)
{
    if (d->lock)
        return;
    for (int i = 0; i < L_N; i++)
        d->val[d->ch][i] = gtk_range_get_value(GTK_RANGE(d->scale[i]));
    double *v = d->val[d->ch];
    if (v[L_IN_WHITE] - v[L_IN_BLACK] < 2) {
        v[L_IN_WHITE] = MIN(255, v[L_IN_BLACK] + 2);
        levels_sync(d);
    }
    levels_changed(d);
}

static void levels_channel(GtkComboBox *cb, LevelsDlg *d)
{
    d->ch = gtk_combo_box_get_active(cb);
    levels_sync(d);
    gtk_widget_queue_draw(d->area);
}

/* Per-channel black/white points at 0.5% clipping, like Auto Levels. */
static void levels_auto(LevelsDlg *d)
{
    guint h[3][256];
    img_histogram(d->img, h);
    for (int c = 0; c < 3; c++) {
        guint64 total = 0, acc = 0;
        for (int i = 0; i < 256; i++)
            total += h[c][i];
        guint64 cut = total / 200;
        int lo = 0, hi = 255;
        while (lo < 254 && (acc += h[c][lo]) <= cut)
            lo++;
        acc = 0;
        while (hi > lo + 2 && (acc += h[c][hi]) <= cut)
            hi--;
        memcpy(d->val[c + 1], level_defaults, sizeof level_defaults);
        d->val[c + 1][L_IN_BLACK] = lo;
        d->val[c + 1][L_IN_WHITE] = hi;
    }
    memcpy(d->val[0], level_defaults, sizeof level_defaults);
    levels_sync(d);
    levels_changed(d);
}

static gboolean levels_draw(GtkWidget *w, cairo_t *cr, LevelsDlg *d)
{
    double x0 = MARGIN, y0 = 6, wd = GRAPH, ht = 110;
    cairo_set_source_rgb(cr, 0.13, 0.13, 0.14);
    cairo_paint(cr);
    draw_hist(cr, d->hist[d->ch], x0, y0, wd, ht);
    double *v = d->val[d->ch];
    double marks[3] = {v[L_IN_BLACK], 0, v[L_IN_WHITE]};
    /* the gamma marker sits where the midtone (50%) of the output maps from */
    marks[1] = v[L_IN_BLACK] + (v[L_IN_WHITE] - v[L_IN_BLACK]) * pow(0.5, v[L_GAMMA]);
    for (int i = 0; i < 3; i++) {
        double x = x0 + marks[i] * wd / 255.0;
        cairo_set_source_rgb(cr, i == 0 ? 0.1 : i == 1 ? 0.55 : 0.95, i == 0 ? 0.1 : i == 1 ? 0.55 : 0.95,
                             i == 0 ? 0.1 : i == 1 ? 0.55 : 0.95);
        cairo_move_to(cr, x, y0 + ht + 2);
        cairo_line_to(cr, x - 6, y0 + ht + 12);
        cairo_line_to(cr, x + 6, y0 + ht + 12);
        cairo_close_path(cr);
        cairo_fill_preserve(cr);
        cairo_set_source_rgb(cr, 0.7, 0.7, 0.7);
        cairo_set_line_width(cr, 1);
        cairo_stroke(cr);
    }
    channel_color(cr, d->ch);
    cairo_rectangle(cr, x0 + 0.5, y0 + 0.5, wd, ht);
    cairo_stroke(cr);
    return TRUE;
}

gboolean levels_dialog(GtkWindow *parent, GdkPixbuf *img, guchar out[3][256], LutPreviewFn preview, gpointer data)
{
    LevelsDlg d = {.preview = preview, .data = data, .img = img};
    for (int c = 0; c < 4; c++)
        memcpy(d.val[c], level_defaults, sizeof level_defaults);
    norm_histograms(img, d.hist);

    d.dlg = gtk_dialog_new_with_buttons("Levels", parent, GTK_DIALOG_DESTROY_WITH_PARENT,
                                        "_Auto", 2, "_Reset", 1, "_Cancel", GTK_RESPONSE_CANCEL,
                                        "_OK", GTK_RESPONSE_OK, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(d.dlg), GTK_RESPONSE_OK);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(box), 10);
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_pack_start(GTK_BOX(row), gtk_label_new("Channel:"), FALSE, FALSE, 0);
    d.combo = gtk_combo_box_text_new();
    for (int c = 0; c < 4; c++)
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(d.combo), channel_names[c]);
    gtk_combo_box_set_active(GTK_COMBO_BOX(d.combo), 0);
    gtk_box_pack_start(GTK_BOX(row), d.combo, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), row, FALSE, FALSE, 0);
    d.area = gtk_drawing_area_new();
    gtk_widget_set_size_request(d.area, GRAPH + 2 * MARGIN, 136);
    gtk_box_pack_start(GTK_BOX(box), d.area, FALSE, FALSE, 0);

    static const struct { const char *label; double min, max, step; int digits; } p[L_N] = {
        {"Input black", 0, 253, 1, 0}, {"Gamma (midtones)", 0.1, 9.99, 0.01, 2}, {"Input white", 2, 255, 1, 0},
        {"Output black", 0, 255, 1, 0}, {"Output white", 0, 255, 1, 0},
    };
    GtkWidget *g = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(g), 4);
    gtk_grid_set_column_spacing(GTK_GRID(g), 10);
    for (int i = 0; i < L_N; i++) {
        GtkWidget *l = gtk_label_new(p[i].label);
        gtk_widget_set_halign(l, GTK_ALIGN_START);
        d.scale[i] = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, p[i].min, p[i].max, p[i].step);
        gtk_scale_set_digits(GTK_SCALE(d.scale[i]), p[i].digits);
        gtk_scale_set_value_pos(GTK_SCALE(d.scale[i]), GTK_POS_RIGHT);
        gtk_widget_set_hexpand(d.scale[i], TRUE);
        gtk_grid_attach(GTK_GRID(g), l, 0, i, 1, 1);
        gtk_grid_attach(GTK_GRID(g), d.scale[i], 1, i, 1, 1);
    }
    levels_sync(&d);
    for (int i = 0; i < L_N; i++)
        g_signal_connect(d.scale[i], "value-changed", G_CALLBACK(levels_scale), &d);
    gtk_box_pack_start(GTK_BOX(box), g, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(d.dlg))), box, TRUE, TRUE, 0);
    g_signal_connect(d.area, "draw", G_CALLBACK(levels_draw), &d);
    g_signal_connect(d.combo, "changed", G_CALLBACK(levels_channel), &d);
    gtk_widget_show_all(d.dlg);
    levels_changed(&d);

    int r;
    while ((r = dialog_run(GTK_DIALOG(d.dlg))) == 1 || r == 2) {
        if (r == 2) {
            levels_auto(&d);
        } else {
            memcpy(d.val[d.ch], level_defaults, sizeof level_defaults);
            levels_sync(&d);
            levels_changed(&d);
        }
    }
    levels_combined(&d, out);
    gtk_widget_destroy(d.dlg);
    return r == GTK_RESPONSE_OK;
}
